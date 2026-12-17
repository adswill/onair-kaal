// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "playlist_source.h"
#include "aac_adts.h"
#include "aac_mf.h"
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/dict.h>
#include <libavutil/log.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

namespace kaalapp {

namespace {
constexpr double kWebOpen = 45, kWebQuiet = 30;   // seconds: to open a web address (some stations take 25), and without a packet from it

bool curlHere() { return avio_find_protocol_name("libcurl:x") != nullptr; }   // this FFmpeg can go through the system's libcurl (tools/curl-shim.c)

// Why a web address cannot be opened, for the page and the log
std::string webReason(int e, bool late, bool https) {
    if (late || e == AVERROR(ETIMEDOUT)) return "the server does not answer";
    if (e == AVERROR_HTTP_NOT_FOUND) return "the server says there is nothing there (404)";
    if (e == AVERROR_HTTP_UNAUTHORIZED || e == AVERROR_HTTP_FORBIDDEN) return "the server does not let this app in (401 or 403)";
    if (e == AVERROR_HTTP_BAD_REQUEST || e == AVERROR_HTTP_OTHER_4XX) return "the server refuses the request";
#ifdef AVERROR_HTTP_TOO_MANY_REQUESTS   // newer FFmpeg only; older ones lack it
    if (e == AVERROR_HTTP_TOO_MANY_REQUESTS) return "the server refuses the request";
#endif
    if (e == AVERROR_HTTP_SERVER_ERROR) return "the server has a fault (5xx)";
    if (e == AVERROR(ECONNREFUSED)) return "the server refuses the connection";
    if (e == AVERROR_INVALIDDATA) return "there is no sound stream at this address";
    if (https && (e == AVERROR(ENOSYS) || e == AVERROR_PROTOCOL_NOT_FOUND)) return "https needs the libcurl library on this system";
    if (e == AVERROR(EIO) || e == AVERROR_EOF) return https ? "no connection, or no secure one" : "no connection";
    char t[AV_ERROR_MAX_STRING_SIZE] = "";
    av_strerror(e, t, sizeof t);
    return t;
}
bool serverSaidNo(int e) { return e == AVERROR_HTTP_NOT_FOUND || e == AVERROR_HTTP_UNAUTHORIZED || e == AVERROR_HTTP_FORBIDDEN || e == AVERROR_HTTP_BAD_REQUEST || e == AVERROR_HTTP_OTHER_4XX || e == AVERROR_HTTP_SERVER_ERROR; }
}  // namespace

struct TrackDecoder::Impl {
    AVFormatContext* fmt = nullptr;
    AVCodecContext* ctx = nullptr;
    SwrContext* swr = nullptr;
    AVPacket* pk = nullptr;
    AVFrame* fr = nullptr;
    AVChannelLayout outL{};
    int si = -1, rate = 48000;
    double seconds = 0;
    std::string title, artist;
    const std::atomic<bool>* stop = nullptr;
    std::vector<float> buf;   // decoded, not yet handed out
    size_t pos = 0;
    bool drained = false;
#ifdef KAAL_SYS_AAC
    // AAC on Windows and Linux: FFmpeg reads the container, the system decodes (the packages ship no AAC decoder). Opened at the first packet, which
    // shows whether the packets carry ADTS headers (MPEG-TS, HLS) or not (MP4).
    bool sysAac = false;
    std::unique_ptr<SysAacDecoder> sys;
    std::vector<float> sysOut;
    std::vector<std::pair<size_t, size_t>> adtsFrames;
    int swrRate = 0, swrChannels = 0, badRun = 0;
    int asRate = 0, asChannels = 0;   // as the ADTS header had them when sys was opened
    static constexpr int kMostBad = 250;   // packets in a row (5 s) that cannot be decoded: then it is no use
    // One packet. A damaged one is left out, as FFmpeg's own decoders do: it once ended the stream.
    bool sysPacket(const AVPacket* p) {
        if (sysDecode(p)) { badRun = 0; return true; }
        if (++badRun > kMostBad) return false;   // the first packet of a broadcast one joins is often cut in half
        return true;
    }
    bool sysDecode(const AVPacket* p) {
        const AVCodecParameters* cp = fmt->streams[si]->codecpar;
        // MPEG-TS / HLS: ADTS frames. Their headers are taken off and give the rate, channels and AudioSpecificConfig, which the container
        // does not (FFmpeg has no AAC decoder to probe with); the decoder then gets plain frames as from an .m4a.
        AdtsInfo ai;
        adtsFrames.clear();
        const bool adts = adtsSplit(p->data, (size_t)std::max(0, p->size), ai, adtsFrames);
        if (sys && adts && ai.rate > 0 && ai.channels > 0 && (ai.rate != asRate || ai.channels != asChannels)) sys.reset();   // the station changed its sound
        if (!sys) {
            if (adts) { asRate = ai.rate; asChannels = ai.channels; }
            sys = std::make_unique<SysAacDecoder>();
            const bool ok = adts ? ai.rate > 0 && ai.channels > 0 && sys->open(ai.asc, 2, ai.rate, ai.channels, false)
                                 : sys->open(cp->extradata, (size_t)std::max(0, cp->extradata_size), cp->sample_rate, std::max(1, cp->ch_layout.nb_channels), false);
            if (!ok) { sys.reset(); return false; }
        }
        sysOut.clear();
        bool good = true;
        if (adts) { for (const auto& [o, n] : adtsFrames) good = sys->decode(p->data + o, n, sysOut) && good; }
        else good = sys->decode(p->data, (size_t)p->size, sysOut);
        const int frames = (int)(sysOut.size() / (size_t)std::max(1, sys->channels()));
        if (frames <= 0) return good;
        if (!swr || swrRate != sys->rate() || swrChannels != sys->channels()) {   // known for sure once something came out (HE-AAC plays at twice the rate its header names)
            swrRate = sys->rate(); swrChannels = sys->channels();
            AVChannelLayout inL{};
            av_channel_layout_default(&inL, swrChannels);
            swr_free(&swr);
            swr_alloc_set_opts2(&swr, &outL, AV_SAMPLE_FMT_FLT, rate, &inL, AV_SAMPLE_FMT_FLT, swrRate, 0, nullptr);
            av_channel_layout_uninit(&inL);
            if (!swr || swr_init(swr) < 0) { swr_free(&swr); return false; }
        }
        const int maxOut = (int)((int64_t)frames * rate / sys->rate() + 256);
        const size_t at = buf.size();
        buf.resize(at + (size_t)maxOut * 2);
        uint8_t* out[1] = {(uint8_t*)(buf.data() + at)};
        const uint8_t* in[1] = {(const uint8_t*)sysOut.data()};
        const int got = swr_convert(swr, out, maxOut, in, frames);
        buf.resize(at + (size_t)std::max(0, got) * 2);
        return true;   // what came out is played even when a part of the packet was damaged
    }
#endif
    // A server that stops answering must not hold the reader for ever, whichever way it is reached.
    std::chrono::steady_clock::time_point until{};
    void allow(double seconds) { until = std::chrono::steady_clock::now() + std::chrono::milliseconds((long long)(1000 * seconds)); }
    bool late() const { return std::chrono::steady_clock::now() > until; }
    static int interrupted(void* me) { const Impl& d = *static_cast<const Impl*>(me); return (d.stop && d.stop->load()) || d.late(); }
    bool web = false;
    bool followed = false;   // a playlist link has led here
    int openWeb(const std::string& path, bool curl, bool hls = false);
    std::string textAt(const std::string& path, bool curl);

    ~Impl() {
        if (fr) av_frame_free(&fr);
        if (pk) av_packet_free(&pk);
        if (swr) swr_free(&swr);
        if (ctx) avcodec_free_context(&ctx);
        if (fmt) avformat_close_input(&fmt);
        av_channel_layout_uninit(&outL);
        av_channel_layout_uninit(&inL);
    }
    int inRate = 0, inFormat = -1;   // what swr was made for, with inL; a web stream may change all three on the way (advertisements)
    AVChannelLayout inL{};
    bool resampleFrom(const AVChannelLayout& l, int format, int hz) {
        if (swr && inRate == hz && inFormat == format && av_channel_layout_compare(&inL, &l) == 0) return true;
        if (swr) swr_free(&swr);
        inRate = hz; inFormat = format;
        av_channel_layout_uninit(&inL);
        if (l.order == AV_CHANNEL_ORDER_UNSPEC) av_channel_layout_default(&inL, l.nb_channels);
        else if (av_channel_layout_copy(&inL, &l) < 0) return false;
        swr_alloc_set_opts2(&swr, &outL, AV_SAMPLE_FMT_FLT, rate, &inL, (AVSampleFormat)format, hz, 0, nullptr);
        if (swr && swr_init(swr) >= 0) return true;
        swr_free(&swr);
        return false;
    }
    void append(AVFrame* f) {
        const int hz = f->sample_rate > 0 ? f->sample_rate : ctx->sample_rate;
        if (f->ch_layout.nb_channels <= 0 || hz <= 0 || !resampleFrom(f->ch_layout, f->format, hz)) return;
        const int maxOut = (int)((int64_t)f->nb_samples * rate / hz + 256);
        const size_t at = buf.size();
        buf.resize(at + (size_t)maxOut * 2);
        uint8_t* out[1] = {(uint8_t*)(buf.data() + at)};
        const int got = swr_convert(swr, out, maxOut, (const uint8_t**)f->extended_data, f->nb_samples);
        buf.resize(at + (size_t)std::max(0, got) * 2);
    }
    // more decoded sound into buf; false when the file is over
    bool fill() {
        if (drained) return false;
        if (web) allow(kWebQuiet);
        while (av_read_frame(fmt, pk) >= 0) {
            if (pk->stream_index != si) { av_packet_unref(pk); continue; }
#ifdef KAAL_SYS_AAC
            if (sysAac) { const bool ok = sysPacket(pk); av_packet_unref(pk); if (!ok) { drained = true; return false; } return true; }
#endif
            if (avcodec_send_packet(ctx, pk) == 0)
                while (avcodec_receive_frame(ctx, fr) == 0) append(fr);
            av_packet_unref(pk);
            return true;
        }
        if (ctx) {
            avcodec_send_packet(ctx, nullptr);
            while (avcodec_receive_frame(ctx, fr) == 0) append(fr);
        }
        if (swr) {   // what the resampler still holds
            const size_t at = buf.size();
            buf.resize(at + 8192 * 2);
            uint8_t* out[1] = {(uint8_t*)(buf.data() + at)};
            const int got = swr_convert(swr, out, 8192, nullptr, 0);
            buf.resize(at + (size_t)std::max(0, got) * 2);
        }
        drained = true;
        return true;
    }
};

TrackDecoder::TrackDecoder() : p_(new Impl) {}
TrackDecoder::~TrackDecoder() = default;
double TrackDecoder::seconds() const { return p_->seconds; }
std::string TrackDecoder::title() const { return p_->title; }
std::string TrackDecoder::artist() const { return p_->artist; }
void TrackDecoder::setInterrupt(const std::atomic<bool>* stop) { p_->stop = stop; }
std::string TrackDecoder::streamTitle() const {
    if (!p_->fmt) return "";
    uint8_t* v = nullptr;
    if (av_opt_get(p_->fmt, "icy_metadata_packet", AV_OPT_SEARCH_CHILDREN, &v) < 0 || !v) return "";
    const std::string s = (const char*)v;
    av_free(v);
    const size_t a = s.find("StreamTitle='");
    if (a == std::string::npos) return "";
    const size_t e = s.find("';", a + 13);
    return e == std::string::npos ? "" : s.substr(a + 13, e - a - 13);
}

// The best audio there is a decoder for (an HLS stream may offer AC-3 beside AAC). None decodable: the first audio stream, by hand. av_find_best_stream
// passes over audio whose rate and channels are unknown, which is what MPEG-TS AAC looks like when FFmpeg has no AAC decoder to probe with.
// On Windows and Linux the system decodes it; elsewhere the error names it.
static int audioStream(AVFormatContext* f) {
    const AVCodec* usable = nullptr;
    const int s = av_find_best_stream(f, AVMEDIA_TYPE_AUDIO, -1, -1, &usable, 0);
    if (s >= 0) return s;
    for (unsigned i = 0; i < f->nb_streams; i++) if (f->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) return (int)i;
    return -1;
}

// Opens a web address and finds its audio; a negative FFmpeg error when it cannot.
int TrackDecoder::Impl::openWeb(const std::string& path, bool curl, bool hls) {
    AVDictionary* opts = nullptr;
    fmt = avformat_alloc_context();
    if (!fmt) return AVERROR(ENOMEM);
    fmt->interrupt_callback = {&Impl::interrupted, this};
    allow(kWebOpen);
    av_dict_set(&opts, "rw_timeout", "10000000", 0);   // 10 s of silence from the server ends the attempt
    av_dict_set(&opts, "protocol_whitelist", "http,https,tcp,tls,crypto,libcurl", 0);   // a web address never reads files (crypto: HLS AES-128 segments)
    av_dict_set(&opts, "user_agent", "OnAir-KAAL", 0);   // some servers turn FFmpeg's own name away
    av_dict_set(&opts, "extension_picky", "0", 0);       // HLS: segments may have any name (.php, none at all); what is in them decides
    av_dict_set(&opts, "seg_max_retry", "3", 0);         // and one that fails is asked for again
    if (curl) { av_dict_set(&opts, "prefer_libcurl", "1", 0); av_dict_set(&opts, "connect_timeout", "10", 0); av_dict_set(&opts, "max_retries", "2", 0); }
    int e = avformat_open_input(&fmt, path.c_str(), hls ? av_find_input_format("hls") : nullptr, &opts);
    av_dict_free(&opts);
    if (e < 0) { fmt = nullptr; return e; }
    if ((e = avformat_find_stream_info(fmt, nullptr)) < 0) return e;
    si = audioStream(fmt);
    return si < 0 ? AVERROR_INVALIDDATA : 0;
}

// The beginning of what is at a web address.
std::string TrackDecoder::Impl::textAt(const std::string& path, bool curl) {
    AVDictionary* opts = nullptr;
    av_dict_set(&opts, "rw_timeout", "10000000", 0);
    av_dict_set(&opts, "user_agent", "OnAir-KAAL", 0);
    if (curl) av_dict_set(&opts, "prefer_libcurl", "1", 0);
    const AVIOInterruptCB stopper{&Impl::interrupted, this};
    AVIOContext* io = nullptr;
    const int e = avio_open2(&io, path.c_str(), AVIO_FLAG_READ, &stopper, &opts);
    av_dict_free(&opts);
    if (e < 0) return "";
    std::string text(16384, '\0');
    size_t n = 0;
    for (int k; n < text.size() && (k = avio_read(io, (unsigned char*)&text[n], (int)(text.size() - n))) > 0;) n += (size_t)k;
    avio_closep(&io);
    text.resize(n);
    return text;
}

bool TrackDecoder::open(const std::string& path, int rate, std::string& err) {
    Impl& d = *p_;
    d.rate = rate;
    static std::once_flag quiet;
    std::call_once(quiet, [] { av_log_set_level(AV_LOG_ERROR); });   // FFmpeg's notes (HLS names every segment it opens) stay out of the console
    d.web = path.find("://") != std::string::npos;
    if (!d.web) {
        if (avformat_open_input(&d.fmt, path.c_str(), nullptr, nullptr) < 0) { d.fmt = nullptr; err = "cannot open " + path; return false; }
        if (avformat_find_stream_info(d.fmt, nullptr) < 0) { err = "cannot read " + path; return false; }
        d.si = audioStream(d.fmt);
        if (d.si < 0) { err = "no audio in " + path; return false; }
    } else {
        // FFmpeg's own network first; what that cannot do goes through the system's libcurl: https on Linux, servers that want TLS 1.3 on macOS, and an
        // http playlist whose segments are https.
        avformat_network_init();
        const bool https = path.rfind("https://", 0) == 0;
#ifdef __linux__
        bool curl = https && curlHere();
#else
        bool curl = false;
#endif
        for (;; curl = true) {
            const int e = d.openWeb(path, curl);
            if (e >= 0) break;
            if (e == AVERROR_INVALIDDATA) {
                const std::string text = d.textAt(path, curl);
                if (text.find("#EXTM3U") < 4 && text.find("#EXT-X-") != std::string::npos) {   // HLS whose address and type do not say so: FFmpeg turns it away unless told
                    if (d.fmt) avformat_close_input(&d.fmt);
                    if (d.openWeb(path, curl, true) >= 0) break;
                }
                const std::string to = playlistLink(text);   // a .pls or .m3u link, as radio pages have them: a text with the stream's address
                if (!to.empty() && to != path && !d.followed) {
                    if (d.fmt) avformat_close_input(&d.fmt);
                    d.followed = true;
                    return open(to, rate, err);
                }
            }
            err = webReason(e, d.late(), https);
            if (d.fmt) avformat_close_input(&d.fmt);
            if (curl || !curlHere() || serverSaidNo(e) || d.late() || (d.stop && d.stop->load())) return false;
        }
    }
    for (unsigned i = 0; i < d.fmt->nb_streams; i++) if ((int)i != d.si) d.fmt->streams[i]->discard = AVDISCARD_ALL;   // HLS then fetches only the audio rendition
    AVStream* st = d.fmt->streams[d.si];
    const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);   // AAC: Apple's decoder (aac_at) in the macOS packages
    av_channel_layout_default(&d.outL, 2);
#ifdef KAAL_SYS_AAC
    if (!codec && st->codecpar->codec_id == AV_CODEC_ID_AAC) {
        err = SysAacDecoder::missing();
        if (!err.empty()) return false;
        d.sysAac = true;   // set up at the first packet
    } else
#endif
    {
        d.ctx = codec ? avcodec_alloc_context3(codec) : nullptr;
        if (!d.ctx || avcodec_parameters_to_context(d.ctx, st->codecpar) < 0 || avcodec_open2(d.ctx, codec, nullptr) < 0) {
            err = st->codecpar->codec_id == AV_CODEC_ID_AAC ? "AAC cannot be decoded on this system" : "cannot decode " + path;
            return false;
        }
        if (d.ctx->sample_rate > 0 && d.ctx->ch_layout.nb_channels > 0 && d.ctx->sample_fmt != AV_SAMPLE_FMT_NONE && !d.resampleFrom(d.ctx->ch_layout, d.ctx->sample_fmt, d.ctx->sample_rate)) { err = "cannot resample " + path; return false; }
    }
    d.pk = av_packet_alloc();
    d.fr = av_frame_alloc();
    if (!d.pk || !d.fr) { err = "out of memory"; return false; }
    if (st->duration > 0 && st->time_base.den > 0) d.seconds = (double)st->duration * av_q2d(st->time_base);
    else if (d.fmt->duration > 0) d.seconds = (double)d.fmt->duration / AV_TIME_BASE;
    for (AVDictionary* m : {d.fmt->metadata, st->metadata}) {
        if (!m) continue;
        if (AVDictionaryEntry* e = av_dict_get(m, "title", nullptr, 0); e && d.title.empty()) d.title = e->value;
        if (AVDictionaryEntry* e = av_dict_get(m, "artist", nullptr, 0); e && d.artist.empty()) d.artist = e->value;
    }
    return true;
}

int TrackDecoder::read(float* stereo, int frames) {
    Impl& d = *p_;
    int i = 0;
    while (i < frames) {
        if (d.pos + 1 >= d.buf.size()) {
            d.buf.clear();
            d.pos = 0;
            if (!d.fill()) break;
            continue;
        }
        const size_t have = (d.buf.size() - d.pos) / 2;
        const size_t k = std::min((size_t)(frames - i), have);
        std::memcpy(stereo + 2 * (size_t)i, d.buf.data() + d.pos, k * 2 * sizeof(float));
        d.pos += k * 2;
        i += (int)k;
    }
    return i;
}

std::string playlistLink(const std::string& text) {
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find_first_of("\r\n", at);
        if (end == std::string::npos) end = text.size();
        std::string l = text.substr(at, end - at);
        at = end + 1;
        while (!l.empty() && (l.back() == ' ' || l.back() == '\t')) l.pop_back();
        if (l.rfind("\xEF\xBB\xBF", 0) == 0) l.erase(0, 3);
        if (l.find('\0') != std::string::npos) return "";   // not a text
        if (l.size() > 5 && (l.rfind("File", 0) == 0 || l.rfind("file", 0) == 0)) { const size_t q = l.find('='); if (q != std::string::npos && q < 8) l.erase(0, q + 1); }
        if (l.rfind("http://", 0) == 0 || l.rfind("https://", 0) == 0) return l;
        if (!l.empty() && l[0] == '<') return "";   // a web page
    }
    return "";
}

std::string nextSongText(const PlaylistStatus& s) {
    std::string t = s.next.path.empty() ? "Next: the end of the list" : "Next: " + nowPlayingFor(s.next.path, s.next.title, s.next.artist);
    if (s.nextIn >= 0) {
        const int sec = (int)std::ceil(s.nextIn);
        char b[32];
        if (sec < 60) std::snprintf(b, sizeof b, ", in %d s", sec);
        else std::snprintf(b, sizeof b, ", in %d:%02d", sec / 60, sec % 60);
        t += b;
    }
    return t;
}

std::string readTitleTag(const std::string& path) {
    TrackDecoder d;
    std::string err;
    return d.open(path, 48000, err) ? d.title() : "";
}

PlaylistSource::PlaylistSource(const SlotConfig& c, int rate) : cfg_(c), rate_(rate > 0 ? rate : 1) {
    cfg_.sanitize();
    list_ = std::make_shared<List>(cfg_);
}

PlaylistCursor PlaylistSource::cursorFor(const std::shared_ptr<List>& l, const SlotConfig& c) {
    return PlaylistCursor(l->tracks.size(), l->shuffle, c.seed, l->repeat, [l](size_t i) { return !l->bad[i] && trackExists(l->tracks[i]); });
}

void PlaylistSource::Spot::step(int dir, bool manual) {
    const bool here = standIn && dir > 0;
    standIn = false;
    number += dir;
    if (here) return;
    if (dir > 0) c.next(manual); else c.prev();
}

PlaylistSource::Spot PlaylistSource::placeOf(const std::string& path, int near) const {
    Spot n;
    n.c = cursorFor(list_, cfg_);
    n.c.start();
    const int count = (int)list_->tracks.size();
    if (near < 0 || count == 0) { n.standIn = true; return n; }   // nothing was playing: the list starts at its first song
    const int at = findTrack(list_->tracks, path, near);
    n.c.jumpTo((size_t)(at >= 0 ? at : std::min(near, count - 1)));
    n.standIn = at < 0;
    return n;
}

void PlaylistSource::replace(Entry& e) const {
    const int64_t number = e.spot.number;
    e.spot = placeOf(e.track.path, e.spot.c.current());
    e.spot.number = number;
    e.track.index = e.spot.standIn ? -1 : e.spot.c.current();
}

void PlaylistSource::update(const SlotConfig& c) {
    std::lock_guard<std::mutex> l(mu_);
    cfg_ = c;
    cfg_.sanitize();
    if (cfg_.tracks == list_->tracks && cfg_.shuffle == list_->shuffle && cfg_.repeat == list_->repeat) return;   // only names changed
    const std::shared_ptr<List> old = std::move(list_);
    list_ = std::make_shared<List>(cfg_);
    if (line_.empty()) return;
    for (Entry& e : line_) replace(e);
    if (picked_ && pickAt_ < 0 && !pick_.standIn) {   // a click that waits for the next pull(): the same song, or the one in its place
        const int was = pick_.c.current();
        const int64_t number = pick_.number;
        if (was >= 0) { pick_ = placeOf(old->tracks[(size_t)was], was); pick_.number = number; }
        else { pick_ = line_.back().spot; pick_.step(1, true); }   // it was the end of the list
        pick_.standIn = false;
    } else followRemoved();
    st_.cur.index = line_.back().track.index;
    nextOfNewest();
}

// The song pulled last may have left the list: the one in its place starts at the next pull()
void PlaylistSource::followRemoved() {
    const bool waiting = picked_ && pickAt_ < 0;
    if (line_.back().spot.standIn) {
        pick_ = line_.back().spot;
        if (picked_ && !waiting) pick_.standIn = false;   // it was clicked for: the next click goes one further
        picked_ = true;
        pickAt_ = -1;
        pickDir_ = 1;
    } else if (waiting && pick_.standIn) picked_ = false;   // it is back
}

SlotConfig PlaylistSource::config() const {
    std::lock_guard<std::mutex> l(mu_);
    return cfg_;
}

void PlaylistSource::setSent(std::function<double()> fn) {
    std::lock_guard<std::mutex> l(mu_);
    sent_ = std::move(fn);
}

double PlaylistSource::sentFrames() const { return sent_ ? std::max(0.0, sent_() * rate_) : pulled_; }

void PlaylistSource::advance() {
    const double now = sentFrames();
    while (line_.size() > 1 && (!sent_ || line_[1].startFrame <= now)) {
        line_.pop_front();
        if (picked_ && pickAt_ >= 0 && --pickAt_ <= 0) picked_ = false;   // the chosen song is on the air
    }
}

void PlaylistSource::choose(int dir) {
    std::lock_guard<std::mutex> l(mu_);
    step(dir);
}

bool PlaylistSource::playSong(int idx) {
    std::lock_guard<std::mutex> l(mu_);
    if (line_.empty() || idx < 0 || idx >= (int)list_->tracks.size()) return false;
    auto chosen = [&] { return !picked_ ? line_[0].spot.c.current() : pickAt_ >= 0 ? line_[(size_t)pickAt_].spot.c.current() : pick_.c.current(); };
    const bool picked = picked_;
    const int at = pickAt_, dir = pickDir_;
    const Spot was = pick_;
    // Forward through this round and the next one; a list that plays once ends on the way, then back to its first song.
    const int n = 2 * (int)list_->tracks.size();
    for (const int way : {1, -1})
        for (int i = 0; i < n; i++) {
            step(way);
            const int now = chosen();
            if (now == idx) return true;
            if (now < 0) break;
        }
    picked_ = picked; pickAt_ = at; pickDir_ = dir; pick_ = was;
    return false;
}

void PlaylistSource::step(int dir) {
    if (line_.empty()) return;
    advance();
    const int at = picked_ ? pickAt_ : 0;   // -1: a chosen song that has not been pulled
    clicks_++;
    pickDir_ = dir;
    if (dir > 0 && at >= 0 && at + 1 < (int)line_.size() && line_[(size_t)at + 1].spot.c.place() != line_[(size_t)at].spot.c.place()) {
        pickAt_ = at + 1;   // the list has moved on to it by itself
        pick_ = line_[(size_t)pickAt_].spot;
    } else {
        if (at >= 0) pick_ = line_[(size_t)at].spot;
        pick_.step(dir, true);
        pickAt_ = -1;
        const Spot& newest = line_.back().spot;   // clicked back to the song that is playing: it carries on
        if (!newest.standIn && newest.c.place() == pick_.c.place()) pickAt_ = (int)line_.size() - 1;
    }
    picked_ = pickAt_ != 0;
}

TrackInfo PlaylistSource::trackAt(int idx) const {
    TrackInfo t;
    if (idx < 0) return t;
    t.index = idx;
    t.path = list_->tracks[(size_t)idx];
    t.label = fileStem(t.path);
    return t;
}

void PlaylistSource::nextOfNewest() { st_.next = trackAt(line_.back().spot.c.peekNext()); }

bool PlaylistSource::open(const std::string& path) {
    auto d = std::make_unique<TrackDecoder>();
    std::string err;
    if (!d->open(path, rate_, err)) return false;
    dec_ = std::move(d);
    freshOpen_ = true;
    return true;
}

void PlaylistSource::play(Spot s, int dir, uint64_t click, std::shared_ptr<List> l, double atSec) {
    s.standIn = false;
    const int64_t number = s.number;
    while (s.c.current() >= 0 && !open(l->tracks[(size_t)s.c.current()])) {   // an unreadable file is skipped
        l->bad[(size_t)s.c.current()] = 1;
        s.step(dir, true);
        s.number = number;   // it had no turn
    }
    const int idx = s.c.current();
    if (idx < 0) dec_.reset();
    silence_ = 0;
    if (early_ && idx >= 0) {
        for (const SongStart& b : early_->starts()) {
            if (b.number != number || b.path != l->tracks[(size_t)idx]) continue;
            const double ahead = std::fmod(b.frame - (blockStart_ + atSec * rate_), packet_);   // whole numbers, also as double
            silence_ = (size_t)std::llround(ahead < 0 ? ahead + packet_ : ahead) % (size_t)packet_;
        }
        atSec += (double)silence_ / rate_;
    }
    std::lock_guard<std::mutex> g(mu_);
    Entry e;
    if (idx >= 0) {
        e.track.index = idx;
        e.track.path = l->tracks[(size_t)idx];
        e.track.title = dec_->title();
        e.track.label = trackLabel(e.track.path, e.track.title);
        e.track.artist = dec_->artist();
        e.track.seconds = dec_->seconds();
    }
    e.spot = std::move(s);
    e.startFrame = std::round(blockStart_ + atSec * rate_);
    e.number = ++st_.changes;
    const bool edited = l != list_;   // while the file was being opened
    if (edited) replace(e);
    line_.push_back(std::move(e));
    if (picked_ && pickAt_ < 0 && click == clicks_) pickAt_ = (int)line_.size() - 1;
    if (edited && !(picked_ && pickAt_ < 0 && !pick_.standIn)) followRemoved();
    st_.cur = line_.back().track;
    st_.finished = idx < 0;
    number_ = (uint16_t)(steady_ ? number : (int64_t)st_.changes);
    if (idx < 0) { if (!ended_) ended_ = SongStart{steady_ ? number : (int64_t)st_.changes, std::string(), line_.back().startFrame}; }
    else {
        ended_.reset();
        starts_.push_back({steady_ ? number : (int64_t)st_.changes, line_.back().track.path, line_.back().startFrame});
        if (starts_.size() > kMaxStarts) starts_.pop_front();
    }
    if (idx >= 0) marks_.push_back({number_, st_.cur.label, st_.cur.seconds, atSec});
    nextOfNewest();
    changes_ = st_.changes;
    framesDone_ = 0;
    elapsedFrames_ = 0;
    advance();
}

void PlaylistSource::runAheadOf(PlaylistSource* main) {
    main_ = main;
    steady_ = main->steady_ = true;
}

void PlaylistSource::alignTo(PlaylistSource* early, int packetFrames) {
    early_ = early;
    packet_ = std::max(1, packetFrames);
}

std::vector<PlaylistSource::SongStart> PlaylistSource::starts() const {
    std::lock_guard<std::mutex> l(mu_);
    return {starts_.begin(), starts_.end()};
}

std::optional<PlaylistSource::SongStart> PlaylistSource::ended() const {
    std::lock_guard<std::mutex> l(mu_);
    return ended_;
}

bool PlaylistSource::plan(Plan& p) {
    {
        std::lock_guard<std::mutex> l(mu_);
        if (line_.empty()) return false;
        p.list = list_;
        const bool waiting = picked_ && pickAt_ < 0;   // it starts at the next pull()
        p.at = waiting ? pick_ : line_.back().spot;
        if (!waiting) { p.left = std::max(0.0, st_.cur.seconds + ((double)silence_ - framesDone_) / rate_); return true; }
        if (p.at.standIn) { p.at.number++; p.at.standIn = false; }
    }
    if (p.at.c.current() >= 0) p.left = lengthOf(p.list->tracks[(size_t)p.at.c.current()]);
    return true;
}

double PlaylistSource::lengthOf(const std::string& path) {
    {
        std::lock_guard<std::mutex> l(pmu_);
        const auto it = probe_.find(path);
        if (it != probe_.end()) return it->second.seconds;
    }
    if (path.find("://") != std::string::npos) return 0;
    Probe p{fileStem(path), 0, "", ""};
    TrackDecoder d;
    std::string err;
    if (d.open(path, rate_, err)) p = {trackLabel(path, d.title()), d.seconds(), d.title(), d.artist()};
    std::lock_guard<std::mutex> l(pmu_);
    probe_[path] = p;
    return p.seconds;
}

bool PlaylistSource::stillPlanned(const Plan& p) {
    std::lock_guard<std::mutex> l(mu_);
    Entry& e = line_.back();
    Spot s = p.at;
    if (s.number > e.spot.number) return false;   // the main source has gone past it
    while (s.number < e.spot.number) s.step(1, false);
    const int i = s.c.current();
    if ((i < 0 ? std::string() : p.list->tracks[(size_t)i]) != e.track.path) return false;
    if (list_ != p.list) { list_ = p.list; e.spot = std::move(s); e.track.index = st_.cur.index = i; nextOfNewest(); }   // edited, but not here
    return true;
}

// The early copy's next song. goOn: the one after its own, or one further when the main source is close behind; else a fresh start.
// aheadSec: what the main source has pulled of this block beyond the place where the song starts.
PlaylistSource::Spot PlaylistSource::songAhead(const Plan& p, bool goOn, double aheadSec) {
    Spot s = p.at;
    double lead = p.left + aheadSec;
    const auto further = [&] {   // false: the list ends here
        if (s.c.peekNext() < 0) return false;
        lead += lengthOf(p.list->tracks[(size_t)s.c.current()]);
        s.step(1, false);
        return true;
    };
    s.step(1, false);
    if (goOn) {
        const int64_t mine = line_.back().spot.number;
        while (s.number <= mine && s.c.current() >= 0)
            if (!further()) s.step(1, false);
        if (lead < kEarlyMinLeadSec && s.c.current() >= 0) further();
    } else {
        // a list of songs without a length never adds up
        for (size_t k = 0; lead < kEarlyLeadSec && k < kMaxTracks && s.c.current() >= 0 && further(); k++) {}
    }
    return s;
}

int PlaylistSource::pull(float* stereo, int n) {
    int i = 0;
    int guard = 0;
    bool want = false;
    Spot spot;
    int dir = 1;
    uint64_t click = 0;
    std::shared_ptr<List> list;
    {
        std::lock_guard<std::mutex> l(mu_);
        // the guide's timeline of this block starts with the track that is already playing
        marks_.clear();
        blockSec_ = (double)n / rate_;
        if (!st_.cur.path.empty() && dec_) marks_.push_back({number_, st_.cur.label, st_.cur.seconds, ((double)silence_ - framesDone_) / rate_});
        blockStart_ = pulled_;
        pulled_ += n;
        list = list_;
        click = clicks_;
        if (main_) {}
        else if (line_.empty()) { want = true; spot.c = cursorFor(list_, cfg_); spot.c.start(); }   // the very first track
        else if (picked_ && pickAt_ < 0) {   // a button, or an edit of the list
            const Spot& newest = line_.back().spot;
            if (!pick_.standIn && !newest.standIn && newest.c.place() == pick_.c.place()) pickAt_ = (int)line_.size() - 1;   // the list reached it by itself after the click
            else { want = true; spot = pick_; dir = pickDir_; if (spot.standIn) spot.number++; }
        }
    }
    Plan plan;
    if (main_) {
        if (!main_->plan(plan)) { std::memset(stereo, 0, (size_t)n * 2 * sizeof(float)); return n; }
        if (line_.empty() || !stillPlanned(plan)) { want = true; spot = songAhead(plan, false, (double)n / rate_); }
        std::lock_guard<std::mutex> l(mu_);
        list = list_ = plan.list;
    }
    while (true) {
        if (want) play(std::move(spot), dir, click, list, (double)i / rate_);
        if (i >= n || !dec_) break;
        if (silence_) {
            const size_t k = std::min(silence_, (size_t)(n - i));
            std::memset(stereo + 2 * (size_t)i, 0, k * 2 * sizeof(float));
            silence_ -= k;
            i += (int)k;
        }
        if (i >= n) break;
        const int got = dec_->read(stereo + 2 * (size_t)i, n - i);
        i += got;
        framesDone_ += got;
        elapsedFrames_ = framesDone_;
        std::unique_lock<std::mutex> l(mu_);
        if (got > 0) freshOpen_ = false;
        else if (freshOpen_ && st_.cur.index >= 0) list_->bad[(size_t)st_.cur.index] = 1;   // it opened but has no sound: skip it from now on (it was reopened up to 64 times a block)
        if (i >= n || ++guard > 64) break;
        want = true;   // the track ended: the next one continues inside this block
        dir = 1;
        list = list_;
        click = ~0ull;   // not a click
        if (main_) { l.unlock(); spot = songAhead(plan, true, (double)(n - i) / rate_); continue; }
        spot = line_.back().spot;
        spot.step(1, false);
    }
    if (i < n) std::memset(stereo + 2 * (size_t)i, 0, (size_t)(n - i) * 2 * sizeof(float));
    return n;
}

PlaylistStatus PlaylistSource::onAir() {
    std::lock_guard<std::mutex> l(mu_);
    PlaylistStatus s;
    if (line_.empty()) return s;
    advance();
    const Entry& e = line_.front();
    const double now = sentFrames();
    s.cur = e.track;
    s.changes = e.number;
    s.finished = e.track.path.empty();
    if (!s.finished) s.elapsed = sent_ ? std::max(0.0, now - e.startFrame) / rate_ : elapsedFrames_ / rate_;
    const int at = picked_ ? pickAt_ : line_.size() > 1 ? 1 : 0;
    if (at > 0) { s.next = line_[(size_t)at].track; s.nextIn = (line_[(size_t)at].startFrame - now) / rate_; }
    else if (at < 0) { s.next = trackAt(pick_.c.current()); s.nextIn = (pulled_ - now) / rate_; }
    else { s.next = st_.next; if (s.cur.seconds > 0) s.nextIn = std::max(0.0, s.cur.seconds - s.elapsed); }
    if (s.next.title.empty()) {
        std::lock_guard<std::mutex> p(pmu_);
        const auto it = probe_.find(s.next.path);
        if (it != probe_.end()) { s.next.title = it->second.title; s.next.artist = it->second.artist; s.next.label = it->second.label; }
    }
    return s;
}

dect2::kaalm::GuideSchedule PlaylistSource::guideSchedule(size_t maxUpcoming) {
    dect2::kaalm::GuideSchedule g;
    std::vector<Mark> marks;
    uint64_t counter = 0;
    double blockSec = 0;
    std::shared_ptr<List> list;
    std::vector<int> ahead;
    {
        std::lock_guard<std::mutex> l(mu_);
        marks = marks_;
        blockSec = blockSec_;
        counter = number_;
        list = list_;
        if (!marks.empty()) ahead = line_.back().spot.c.peekAhead(maxUpcoming);
    }
    g.trackCount = (uint16_t)std::min<size_t>(list->tracks.size(), 65535);
    if (marks.empty()) return g;
    for (const Mark& m : marks) {
        dect2::kaalm::GuideTrack t;
        t.counter = m.counter;
        t.title = m.label;
        t.durationSec = (uint16_t)std::min(65535.0, std::floor(m.seconds + 0.5));
        t.startSec = m.atSec;
        g.tracks.push_back(std::move(t));
    }
    std::lock_guard<std::mutex> pl(pmu_);   // the reader thread fills probe_: the guide shows the file name until a file has been read
    bool queued = false;
    for (size_t k = 0; k < ahead.size(); k++) {
        const std::string& path = list->tracks[(size_t)ahead[k]];
        auto it = probe_.find(path);
        if (it == probe_.end() && std::find(pq_.begin(), pq_.end(), path) == pq_.end()) { pq_.push_back(path); queued = true; }
        dect2::kaalm::GuideTrack t;
        t.counter = (uint16_t)(counter + 1 + k);
        t.title = it != probe_.end() ? it->second.label : fileStem(path);
        t.durationSec = it != probe_.end() ? (uint16_t)std::min(65535.0, std::floor(it->second.seconds + 0.5)) : 0;
        t.path = path;
        t.startSec = blockSec + 1.0 + (double)k;   // after the block: only the order matters
        g.tracks.push_back(std::move(t));
    }
    if (queued) {
        if (!probeTh_.joinable()) probeTh_ = std::thread([this] { probeLoop(); });
        pcv_.notify_one();
    }
    return g;
}

void PlaylistSource::probeLoop() {
    std::unique_lock<std::mutex> l(pmu_);
    for (;;) {
        pcv_.wait(l, [this] { return pstop_ || !pq_.empty(); });
        if (pstop_) return;
        const std::string path = pq_.front();
        l.unlock();
        Probe p{fileStem(path), 0, "", ""};
        if (path.find("://") == std::string::npos) {   // a web address is never opened just for its title (it could take seconds)
            TrackDecoder d;
            std::string err;
            if (d.open(path, rate_, err)) { p.label = trackLabel(path, d.title()); p.seconds = d.seconds(); p.title = d.title(); p.artist = d.artist(); }
        }
        l.lock();
        if (!pq_.empty() && pq_.front() == path) pq_.pop_front();
        if (probe_.size() >= kMaxProbes) probe_.clear();   // a list edited for days: the cache starts over instead of growing
        probe_[path] = std::move(p);
    }
}

PlaylistSource::~PlaylistSource() {
    { std::lock_guard<std::mutex> l(pmu_); pstop_ = true; }
    pcv_.notify_all();
    if (probeTh_.joinable()) probeTh_.join();
}

PlaylistStatus PlaylistSource::status() const {
    std::lock_guard<std::mutex> l(mu_);
    PlaylistStatus s = st_;
    s.elapsed = elapsedFrames_.load() / rate_;
    return s;
}

}  // namespace kaalapp
