// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// onair-kaal: the song-list audio source of a slot. Decodes the tracks one after the other (FFmpeg, resampled to 48 kHz stereo like the single-file
// source) and joins them without a gap: the first frames of the next track follow the last frame of the one before inside the same block.
#pragma once
#include <cstdint>
#include "audio_source.h"
#include "playlist.h"
#include "dect2/kaalm/guide.h"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace kaalapp {

struct TrackInfo {
    int index = -1;            // into SlotConfig::tracks, -1 none
    std::string path, title;   // title from the tags ("" when the file has none)
    std::string label;         // trackLabel(path, title)
    std::string artist;        // from the tags, "" when the file has none
    double seconds = 0;        // from the container, 0 when unknown
};

struct PlaylistStatus {
    TrackInfo cur, next;       // next.label only (index, path)
    double elapsed = 0;        // seconds of the current track already played
    uint64_t changes = 0;      // counts every track change (starts at 1 with the first track)
    bool finished = false;     // Play once ran out, or nothing can be played
    double nextIn = -1;        // onAir() only: seconds until `next` is sent, -1 unknown
};

// One file decoded to 48 kHz stereo float.
class TrackDecoder {
public:
    TrackDecoder();
    ~TrackDecoder();
    bool open(const std::string& path, int rate, std::string& err);
    int read(float* stereo, int frames);   // frames made; fewer than asked only at the end of the file
    double seconds() const;
    std::string title() const;
    std::string artist() const;
    // For a web address: open() and read() give up soon after *stop turns true (set it before open).
    void setInterrupt(const std::atomic<bool>* stop);
    std::string streamTitle() const;   // what an Icecast / SHOUTcast station says it is playing, "" when it says nothing
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

// What the screen says about the song after this one: "Next: M83 - Midnight City, in 12 s"
std::string playlistLink(const std::string& text);   // the first web address in a .pls or plain .m3u text, "" none
std::string nextSongText(const PlaylistStatus& onAir);

std::string readTitleTag(const std::string& path);   // the title tag, "" when none or unreadable

class PlaylistSource : public IAudioSource {
public:
    explicit PlaylistSource(const SlotConfig& c, int rate = 48000);
    ~PlaylistSource() override;
    // Always n frames of interleaved stereo (zeros once finished). Called from the transmit thread only.
    int pull(float* stereo, int n);
    size_t read(float* interleaved, size_t frames) override { return (size_t)pull(interleaved, (int)frames); }
    int sampleRate() const override { return rate_; }
    int channels() const override { return 2; }
    // The station was edited while on air (songs added, removed or moved, names changed). The song that is playing carries on if it is still in the
    // list, else the one that took its place starts at the next pull().
    void update(const SlotConfig& c);
    SlotConfig config() const;   // the newest one given to the constructor or update()
    // The buttons. Every click moves the chosen song one further, counted from the song on the air (not from the one pulled last); it starts at the
    // next pull(), or stays as it is when the list has already reached it. onAir().next is the chosen song at once.
    void skip() { choose(1); }
    void previous() { choose(-1); }
    // Goes on with song idx of the list, as pressing Next until it comes up would. False: it is not there or cannot be played.
    bool playSong(int idx);
    // Seconds of this source's sound already sent. Without it the newest song pulled counts as the one on the air. Called from any thread.
    void setSent(std::function<double()> fn);
    PlaylistStatus status() const;   // the newest song pulled: what the block being made carries
    PlaylistStatus onAir();          // the song being sent now, and the one that follows it
    uint64_t changeCount() const { return changes_.load(); }   // cheap: has the track changed since I last looked
    // The song guide of the block the last pull() made (call from the transmit thread right after it): the tracks that played in the block
    // with their start times relative to its first frame (negative: already playing), then the next `maxUpcoming` ones in play order
    // (shuffle and repeat applied) with their length and title when they could be read (0 / file name until then).
    dect2::kaalm::GuideSchedule guideSchedule(size_t maxUpcoming = 8);

    // ---- early copy: a second source plays the same list ahead of this one ---------------------------------------------------------
    // Both are pulled by the same thread, the main one first, with blocks of the same length.
    static constexpr double kEarlyLeadSec = 240;      // the early source starts at least this far ahead, whole songs only
    static constexpr double kEarlyMinLeadSec = 120;   // less than this left (the main source's Next button): it goes one song further at its next song
    // Makes this source the early copy of `main`, which must outlive its pulls. Call before the first pull of either. From then on both count songs by
    // their turn in the play order, so a song has the same number in both, and Previous counts back.
    void runAheadOf(PlaylistSource* main);
    // The songs of this source start at the same place in a packet of this many frames as they did in `early`: where that does not come out by itself
    // (the first song, Next), up to one packet of silence goes before the song. Packets of `early` can then be sent again.
    void alignTo(PlaylistSource* early, int packetFrames);
    struct SongStart { int64_t number; std::string path; double frame; };   // frame: counted from the first pull
    std::vector<SongStart> starts() const;   // the newest kMaxStarts songs pulled, in the order they were played
    std::optional<SongStart> ended() const;   // Play once: where the list came to its end (no path, the number after the last song's)
    uint16_t songNumber() const { return number_.load(); }   // the guide's play counter of the newest song pulled
private:
    struct List {   // one version of the song list; an edit makes a new one
        explicit List(const SlotConfig& c) : tracks(c.tracks), shuffle(c.shuffle), repeat(c.repeat), bad(c.tracks.size()) {}
        std::vector<std::string> tracks;
        bool shuffle;
        RepeatMode repeat;
        std::vector<std::atomic<char>> bad;   // cannot be opened, or has no sound
    };
    struct Spot {   // a place in the play order
        PlaylistCursor c;
        int64_t number = 1;     // its turn, counted over the steps
        bool standIn = false;   // its song was removed: this is the song that took its place, so it is also the next one
        void step(int dir, bool manual);
    };
    struct Entry { Spot spot; TrackInfo track; double startFrame = 0; uint64_t number = 0; };
    static PlaylistCursor cursorFor(const std::shared_ptr<List>& l, const SlotConfig& c);
    void choose(int dir);
    // these with mu_ held
    void step(int dir);
    void advance();                                   // forgets the songs that have been sent
    double sentFrames() const;
    Spot placeOf(const std::string& path, int near) const;   // that song in list_, or the one in its place
    void replace(Entry& e) const;                     // after an edit
    void followRemoved();
    TrackInfo trackAt(int idx) const;                 // index, path and label from the file name
    void nextOfNewest();
    struct Plan { Spot at; double left = 0; std::shared_ptr<List> list; };   // the song being pulled (or chosen to be next), and its seconds still to come
    bool plan(Plan& p);
    double lengthOf(const std::string& path);         // seconds, 0 unknown; reads the file when nobody has yet
    bool stillPlanned(const Plan& p);                 // the early copy's song is still the main source's song of that number
    Spot songAhead(const Plan& p, bool goOn, double aheadSec);
    bool open(const std::string& path);
    void play(Spot s, int dir, uint64_t click, std::shared_ptr<List> l, double atSec);   // transmit thread: opens the song of s (or the first one after it that opens)

    SlotConfig cfg_;
    int rate_;
    // guarded by mu_
    std::shared_ptr<List> list_;
    std::deque<Entry> line_;       // the song on the air, then the ones pulled but not sent yet
    double pulled_ = 0;            // frames asked for so far
    double blockStart_ = 0;        // pulled_ before the last pull()
    std::function<double()> sent_;
    Spot pick_;                    // the chosen song, while it is not on the air yet
    bool picked_ = false;
    int pickAt_ = -1;              // where it is in line_, -1: the next pull() starts it
    int pickDir_ = 1;
    uint64_t clicks_ = 0;

    std::unique_ptr<TrackDecoder> dec_;
    PlaylistSource* main_ = nullptr;    // set: this is the early copy of that one
    PlaylistSource* early_ = nullptr;   // set: songs start where they do in this one's packets
    int packet_ = 0;
    bool steady_ = false;               // songs are numbered by their turn, not by every change
    size_t silence_ = 0;                // frames still to come before the song just opened
    std::deque<SongStart> starts_;      // guarded by mu_
    std::optional<SongStart> ended_;    // guarded by mu_
    static constexpr size_t kMaxStarts = 512;
    std::atomic<uint16_t> number_{0};
    bool freshOpen_ = false;   // dec_ was just opened and has not given a frame yet
    double framesDone_ = 0;
    mutable std::mutex mu_;
    PlaylistStatus st_;
    std::atomic<double> elapsedFrames_{0};
    std::atomic<uint64_t> changes_{0};
    struct Mark { uint16_t counter; std::string label; double seconds; double atSec; };
    std::vector<Mark> marks_;      // the tracks of the last pull(), guarded by mu_
    double blockSec_ = 0;
    struct Probe { std::string label; double seconds; std::string title, artist; };
    // Upcoming files are read ahead on their own thread: opening them on the transmit thread could stall the sound (a sleeping disk, a network folder).
    std::mutex pmu_;
    std::condition_variable pcv_;
    std::map<std::string, Probe> probe_;   // guarded by pmu_; cleared when it passes kMaxProbes
    std::deque<std::string> pq_;           // waiting to be read, guarded by pmu_
    bool pstop_ = false;
    std::thread probeTh_;
    static constexpr size_t kMaxProbes = 4096;
    void probeLoop();
};

}  // namespace kaalapp
