// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

#include "dect2/kaalm/ofdm_stream.h"
#include "echo_place.h"
#include "dect2/kaalm/rxprof.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace dect2::kaalm {

namespace {
constexpr float kGateRatio = 4.5f;
// A match (OfdmAcq::rank) that noise, data symbols or the others' signals do not give by chance: those reach 4.6 at most over a whole search and are mostly 2 to 3,
// a real preamble 5 to 29. Under 37 carriers a clean one gives less than 6, and chance less than 3.4: three quarters of the clean value.
// Another signal than the first is followed only on a sure match. The first one also on less (a real preamble in a deep fade), but then the search goes on beside it.
constexpr float kSureRank = 4.5f, kSureRankNarrow = 0.75f;
constexpr float kCleanPart = 0.75f;   // of a clean preamble's rank, sqrt(carriers - 1)
// Two sure matches are two stations side by side: the one clearly nearer to where the receiver is tuned is meant, not the stronger one. One far from there is
// followed, but its lock stays unsure until it decodes, so that a nearer station whose preamble comes later in the frame still takes over.
constexpr double kFarHz = 2500, kNearerHz = 1000;
constexpr int kUnsureFrames = 3;   // good frames after which an unsure lock is taken as it is
bool sureMatch(const OfdmAcq& a, const OfdmLayout& L) { return a.found && a.rank >= std::min(kSureRank, kSureRankNarrow * std::sqrt((float)(L.cfg().numCarriers - 1))); }
bool betterSure(float rank, double cfoHz, float thanRank, double thanCfoHz) {
    const double d = std::abs(cfoHz) - std::abs(thanCfoHz);
    return std::abs(d) > kNearerHz ? d < 0 : rank > thanRank;
}
constexpr size_t kBlock = 8192;   // analytic signal block (overlap-save): the middle half of every block is kept, the quarter at each end is context
}  // namespace

OfdmStream::OfdmStream(const OfdmConfig& c, const std::vector<OfdmConfig>& others) : rx_(c), echoes_(std::make_unique<EchoPlace>(c)) {
    for (const OfdmConfig& o : others) {
        if (o.fs != c.fs || o.fftSize != c.fftSize || o.cpLen != c.cpLen || o.nSymbols != c.nSymbols) throw std::invalid_argument("kaalm: the signals of a stream must have the same symbols");
        others_.emplace_back(new OfdmReceiver(o));
        otherPtrs_.push_back(others_.back().get());
    }
    const OfdmLayout& L = rx_.layout();
    gateN_ = c.fftSize; gateCp_ = c.cpLen; gateP_ = L.symbolLen();
    const long win = (long)L.frameSamples() + 3L * gateP_;
    const long m0 = std::max(2L, (win - gateN_ - gateCp_) / gateP_);
    gateR_ = (size_t)(m0 * gateP_);
}

// The analytic signal of buf_ is produced once, block by block (a block overlaps the previous one by half; only its middle half is kept, so the wrap around
// of the FFT stays out of the kept samples). The search then reads these samples instead of transforming the whole window again at every step.
void OfdmStream::analyticAdvance() {
    if (zStale_) { z_.clear(); zPos_ = base_; zStale_ = false; gateStale_ = true; }
    const uint64_t end = base_ + bufSize();
    if (cplx_) {   // the input already is the analytic signal: no transform, the new samples are appended as they are
        zPos_ = end;
        return;
    }
    const size_t M = kBlock / 4;
    for (;;) {
        const bool first = zPos_ == base_;
        const uint64_t bs = first ? base_ : zPos_ - M;
        if (bs + kBlock > end) break;
        const std::vector<cf> a = analyticSignal(buf_.data() + (bs - base_), kBlock);
        const size_t from = (size_t)(zPos_ - bs), to = kBlock - M;
        z_.insert(z_.end(), a.begin() + (long)from, a.begin() + (long)to);
        zPos_ += to - from;
    }
}

void OfdmStream::gateReset() {
    gateRing_.assign((size_t)gateCp_, cf(0, 0));
    gateRingE_.assign((size_t)gateCp_, 0.f);
    gateV_.assign(gateR_, cf(0, 0));
    gateVE_.assign(gateR_, 0.f);
    gateS_.assign((size_t)gateP_, std::complex<double>(0, 0));
    gateE_.assign((size_t)gateP_, 0.0);
    gateAcc_ = 0; gateAccE_ = 0;
    gateNext_ = base_;
    gateFirst_ = base_;
    gateStale_ = false;
}

// The cyclic prefix correlation, incrementally: r(i) = z(i) conj(z(i + N)); the sum of r over the cp samples from d is the window value v(d); the per timing phase
// sums S(d mod P) of v over the last whole number of symbol periods are what OfdmReceiver::acquire searches for its timing peak.
void OfdmStream::gateAdvance() {
    analyticAdvance();
    if (gateStale_) gateReset();
    const size_t N = (size_t)gateN_, cp = (size_t)gateCp_, P = (size_t)gateP_;
    const std::vector<cf>& z = zv();
    if (gateNext_ + N >= zPos_) return;
    // the ring slots follow i, d = i + 1 - cp: walk them instead of dividing for each sample
    const size_t R = (size_t)gateR_;
    size_t rs = (size_t)(gateNext_ % cp), slot = (size_t)((gateNext_ + 1 + R - cp % R) % R), ph = (size_t)((gateNext_ + 1 + P - cp % P) % P);
    const cf* za = z.data() + (size_t)(gateNext_ - base_);
    while (gateNext_ + N < zPos_) {   // r(i) needs z(i + N)
        const uint64_t i = gateNext_++;
        const cf a = *za, b = za[N];
        ++za;
        const cf r = a * std::conj(b);
        const float re = 0.5f * (std::norm(a) + std::norm(b));
        gateAcc_ += std::complex<double>(r) - std::complex<double>(gateRing_[rs]);
        gateAccE_ += (double)re - (double)gateRingE_[rs];
        gateRing_[rs] = r; gateRingE_[rs] = re;
        const bool full = i + 1 >= gateFirst_ + cp;   // a full window of cp products: v for the start d = i - cp + 1
        if (full) {
            const cf v((float)gateAcc_.real(), (float)gateAcc_.imag());
            const float ve = (float)gateAccE_;
            gateS_[ph] += std::complex<double>(v) - std::complex<double>(gateV_[slot]);
            gateE_[ph] += (double)ve - (double)gateVE_[slot];
            gateV_[slot] = v; gateVE_[slot] = ve;
        }
        if (++rs == cp) rs = 0;
        if (++slot == R) slot = 0;
        if (++ph == P) ph = 0;
    }
}

bool OfdmStream::gatePass() {
    const size_t P = (size_t)gateP_;
    std::vector<float> m(P);
    float best = 0;
    for (size_t i = 0; i < P; i++) {
        m[i] = (float)(std::abs(gateS_[i]) / (gateE_[i] + 1e-20));
        best = std::max(best, m[i]);
    }
    std::nth_element(m.begin(), m.begin() + (long)(P / 2), m.end());
    const float med = m[P / 2];
    st_.gateRatio = med > 1e-9f ? best / med : 0.f;
    return st_.gateRatio >= kGateRatio;
}

OfdmStream::~OfdmStream() = default;

void OfdmStream::reset() {
    // a receiver that is reset may stay idle for long (the steady state feeds only the one that plays): its buffers give their memory back
    std::vector<float>().swap(buf_); std::vector<cf>().swap(cbuf_); std::vector<cf>().swap(z_); std::vector<cf>().swap(gateV_); std::vector<float>().swap(gateVE_);
    base_ = 0; zStale_ = true; gateStale_ = true; locked_ = false; nextStart_ = 0; echoes_->clear(); cfo_ = 0; drift_ = 0; bad_ = 0; searchedAt_ = 0; tentative_ = false; far_ = false; failingSince_ = 0; on_ = 0; newerAt_ = 0; unsure_ = false; out_.clear();
    st_ = OfdmStreamStatus();
}

void OfdmStream::retuned(double deltaHz, bool hard) {
    if (hard) { reset(); return; }
    cfo_ -= deltaHz;
    st_.cfoHz = cfo_;
}

void OfdmStream::feed(const float* x, size_t n) {
    const size_t at = buf_.size();
    buf_.insert(buf_.end(), x, x + n);
    for (size_t i = at; i < buf_.size(); i++) if (!std::isfinite(buf_[i])) buf_[i] = 0.f;   // one NaN stayed in the search's running sums for good: never a lock again
    process();
}

// A complex input never goes through a real signal: the band keeps its side of DC however far the radio's carrier offset pushes it (a real signal folds at DC,
// so a band 300 Hz above DC lost half its carriers to its own mirror image at a negative offset).
void OfdmStream::feedComplex(const cf* z, size_t n) {
    cplx_ = true;
    const size_t at = cbuf_.size();
    cbuf_.insert(cbuf_.end(), z, z + n);
    for (size_t i = at; i < cbuf_.size(); i++) if (!std::isfinite(cbuf_[i].real()) || !std::isfinite(cbuf_[i].imag())) cbuf_[i] = cf(0.f, 0.f);
    process();
}

size_t OfdmStream::bufSize() const { return cplx_ ? cbuf_.size() : buf_.size(); }

std::vector<cf> OfdmStream::analyticAt(size_t off, size_t n) const {
    if (cplx_) return std::vector<cf>(cbuf_.begin() + (long)off, cbuf_.begin() + (long)(off + n));
    return analyticSignal(buf_.data() + off, n);
}

bool OfdmStream::pop(OfdmStreamFrame& o) {
    if (out_.empty()) return false;
    o = std::move(out_.front());
    out_.pop_front();
    return true;
}

OfdmFrame OfdmStream::refine(const OfdmStreamFrame& f, const OfdmAid& aid) const {
    return receiverOf(f.signal).demodulateFrameAided(*f.z, f.zStart, f.cfoHz, aid);
}

void OfdmStream::trim(size_t keep) {
    if (!zStale_) keep = std::max(keep, kBlock + (size_t)gateN_ + 2 * (size_t)gateP_);   // the search still needs the samples the block analytic signal and the lag-N sums lag behind by
    if (bufSize() <= keep) return;
    const size_t cut = bufSize() - keep;
    // a vector keeps its largest size after an erase: give the memory back once it is mostly unused (the search phase grows these far beyond a lock's needs)
    const auto cutFront = [cut](auto& v) { v.erase(v.begin(), v.begin() + (long)std::min(cut, v.size())); if (v.capacity() > 2 * v.size() + 65536) v.shrink_to_fit(); };
    if (cplx_) cutFront(cbuf_);
    else cutFront(buf_);
    base_ += cut;
    if (!zStale_) {
        if (base_ >= zPos_) { z_.clear(); zPos_ = base_; gateStale_ = true; }
        else if (!cplx_) cutFront(z_);
    }
    searchedAt_ = searchedAt_ > cut ? searchedAt_ - cut : 0;
}

// Sliding search: every F/12 samples try the newest frame's worth of data (the preamble and a few symbols after it are enough, the rest of
// the frame may still be arriving), so the lock comes as soon as the first preamble has passed instead of after a 2.5 frame window.
// Before the first preamble has come the best match is a chance one. Its lock is only unsure: the frame is tried once it is complete, as any other, but until
// something decodes the search goes on and a better match takes over. Otherwise a chance lock hid the real preamble for a frame, or for many when its noise passed for a weak signal.
void OfdmStream::search() {
    const OfdmLayout& L = rx_.layout();
    const int F = L.frameSamples(), P = L.symbolLen();
    const size_t win = (size_t)(F + 3 * P), step = (size_t)std::max(2 * P, F / 12);
    rxprof::RxStage stSync(rxprof::Sync);
    gateAdvance();
    if (bufSize() < (size_t)(4 * P) || bufSize() < searchedAt_ + step) return;
    size_t keep = win;
    if (locked_) {   // the samples of the unsure frame stay
        const long long from = (long long)std::llround(nextStart_) - 2LL * P - (long long)base_;
        keep = std::max(keep, bufSize() - (size_t)std::clamp<long long>(from, 0, (long long)bufSize()));
    }
    trim(keep);
    searchedAt_ = bufSize();
    if (!gatePass()) { st_.gateSkips++; return; }
    st_.searches++;
    const uint64_t now = base_ + bufSize();
    if (!failingSince_) failingSince_ = now;
    const uint64_t failing = now - failingSince_;
    const std::vector<cf>& z = zv();
    const size_t skip = locked_ && z.size() > win ? z.size() - win : 0;   // the newest window only
    const OfdmSearch found = rx_.search(skip ? std::vector<cf>(z.begin() + (long)skip, z.end()) : z, failing > (uint64_t)F * 3 / 2 && (failing / (uint64_t)F) % 2 == 0, otherPtrs_);
    int signal = 0;
    for (int i = 1; i <= (int)others_.size(); i++) {
        const OfdmAcq& b = found.acq[(size_t)i];
        const OfdmAcq& s = found.acq[(size_t)signal];
        if (sureMatch(b, receiverOf(i).layout()) && (signal || sureMatch(s, L) ? betterSure(b.rank, b.cfoHz, s.rank, s.cfoHz) : b.rank > s.rank)) signal = i;
    }
    const OfdmAcq& a = found.acq[(size_t)signal];
    const OfdmAcq& u = found.unknown;
    if (u.found && u.rank >= kSureRank && u.rank > a.rank) {   // nothing here can decode it: no lock. Said when a second preamble follows a whole number of frames after the first.
        const uint64_t at = base_ + (uint64_t)skip + (uint64_t)u.frameStart;
        const double apart = (double)at - (double)newerAt_;
        if (!newerAt_ || std::abs(std::remainder(apart, (double)F)) > L.cfg().cpLen) newerAt_ = at;
        else if (apart > F / 2) { st_.newerFormat = true; st_.newerWord = found.unknownWord; newerAt_ = at; }
        if (tentative_ && unsure_ && !far_ && rank_ < u.rank) { locked_ = tentative_ = unsure_ = false; st_.locked = false; }
        return;
    }
    if (newerAt_ && now > newerAt_ + 3 * (uint64_t)F) { newerAt_ = 0; st_.newerFormat = false; }   // gone
    if (!a.found) return;
    const bool sure = signal || sureMatch(a, L);
    // Near a clean match: position and offset are right too. The first search that holds the preamble may have too few symbols for the timing, gives half the rank and a frame start
    // milliseconds off; the next one has it right.
    const bool clean = a.rank >= kCleanPart * std::sqrt((float)(receiverOf(signal).layout().cfg().numCarriers - 1));
    const double at = (double)(base_ + (uint64_t)skip + (uint64_t)a.frameStart);
    if (locked_) {
        if (far_ ? !sure : tentative_ ? a.rank <= rank_ : !sure) return;
        if (!tentative_ && signal == on_ && std::abs(std::remainder(at - nextStart_, (double)F)) < L.cfg().cpLen && std::abs(a.cfoHz - cfo_) < L.spacingHz()) {
            confirm();   // the lock was right
            return;
        }
        if (far_ && !betterSure(a.rank, a.cfoHz, rank_, cfo_)) return;
    }
    if (!locked_ || !tentative_) st_.relocks++;
    locked_ = true;
    tentative_ = true;
    far_ = sure && clean && std::abs(a.cfoHz) > kFarHz;
    unsure_ = !(sure && clean) || far_;
    if (!unsure_) zStale_ = true;
    unsureFrames_ = 0;
    rank_ = a.rank;
    on_ = signal;
    nextStart_ = at;
    echoes_ = std::make_unique<EchoPlace>(active().layout().cfg());   // each signal has its own grid of reference tones
    cfo_ = a.cfoHz;
    drift_ = 0;
    bad_ = 0;
}

void OfdmStream::confirm() {
    newerAt_ = 0;
    st_.newerFormat = false;
    if (!unsure_) return;
    unsure_ = far_ = false;
    zStale_ = true;
}

void OfdmStream::process() {
    const OfdmLayout& L = rx_.layout();
    const int F = L.frameSamples(), P = L.symbolLen();
    const long long margin = 2LL * P;   // context around a frame for the analytic signal edges and the timing slack
    for (;;) {
        if (!locked_ || unsure_) search();
        if (!locked_) break;
        const long long start = (long long)std::llround(nextStart_);
        const long long hi = start + F + margin;
        if ((long long)(base_ + bufSize()) < hi) break;           // wait for the whole frame plus the tail
        const long long wlo = std::max<long long>(start - margin, (long long)base_);
        rxprof::RxStage stDemod(rxprof::Demod);
        auto zp = std::make_shared<const std::vector<cf>>(analyticAt((size_t)(wlo - (long long)base_), (size_t)(hi - wlo)));
        OfdmStreamFrame of;
        of.startSample = (uint64_t)start;
        of.cfoHz = cfo_;
        of.zStart = (int)(start - wlo);
        of.z = zp;
        of.signal = on_;
        of.frame = active().demodulateFrame(*zp, of.zStart, cfo_);
        const OfdmFrame& fr = of.frame;
        st_.frames++;
        of.good = std::isfinite(fr.snrDb) && fr.snrDb > minSnrDb;
        // The first search that holds the preamble can put the start hundreds of samples off; the pilots of the first frame tell. The tracker below would take
        // a superframe for every 24 samples and nothing would decode meanwhile, so the frame is taken once more from the right place.
        if (of.good && tentative_ && std::abs(fr.timingSamples) > L.cfg().cpLen / 4 && std::abs(fr.timingSamples) < P) {
            const int moved = of.zStart + (int)std::lround(fr.timingSamples);
            if (moved >= 0 && moved + F <= (int)zp->size()) {
                OfdmFrame again = active().demodulateFrame(*zp, moved, cfo_);
                if (std::isfinite(again.snrDb) && again.snrDb > fr.snrDb) {
                    nextStart_ += moved - of.zStart;
                    of.startSample = (uint64_t)((long long)of.startSample + moved - of.zStart);
                    of.zStart = moved;
                    of.frame = std::move(again);
                }
            }
        }
        st_.snrDb = fr.snrDb;
        if (of.good) {
            // AFC and timing: the pilots saw a residual offset and a start error; the drift estimate integrates the timing error
            cfo_ += 0.7 * fr.residualCfoHz;
            const double terr = std::max(-24.0, std::min(24.0, fr.timingSamples));
            const double clockErr = echoes_->add(fr.echoes, nextStart_ - (double)(of.startSample));
            const double by = echoes_->move(0.8 * terr);   // where the mean delay of this frame asks for, if no echo is cut off there
            echoes_->moved(by);
            nextStart_ += F + by + drift_;
            drift_ += echoes_->several() ? 0.1 * clockErr : 0.25 * terr;   // the mean delay of several paths jumps as they fade, their places do not
            drift_ = std::max(-0.01 * F, std::min(0.01 * F, drift_));
            bad_ = 0;
            failingSince_ = 0;
            if (unsure_ && ++unsureFrames_ >= kUnsureFrames) confirm();
        } else {
            nextStart_ += F + drift_;
            std::fill(of.frame.llr.begin(), of.frame.llr.end(), 0.f);   // an unlocked frame carries no information
            if (++bad_ >= maxBad || tentative_) {
                locked_ = false;
                if (!unsure_) searchedAt_ = tentative_ ? bufSize() : 0;   // beside an unsure lock the search never stopped
                unsure_ = far_ = false;
            }   // a lock found in a partial window is dropped at once when its first frame fails
            st_.badFrames++;
        }
        tentative_ = false;
        st_.locked = locked_;
        st_.cfoHz = cfo_;
        st_.driftPpm = drift_ / (double)F * 1e6;
        out_.push_back(std::move(of));
        if (locked_ && !unsure_) {
            const long long keepFrom = (long long)std::llround(nextStart_) - margin;
            if (keepFrom > (long long)base_) trim(bufSize() - (size_t)std::min<long long>(keepFrom - (long long)base_, (long long)bufSize()));
        }
    }
    if (!locked_) trim((size_t)(F + 3 * P) + (size_t)std::max(2 * P, F / 12));
}

}  // namespace dect2::kaalm
