// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-M superframe framing: control stream (service table + metadata chunks), picture carousel records and the byte layout of
// one slot's superframe payload.
//
// Slot payload (the concatenated information bytes of its levels, level 0 first):
//   [control block: kControlBytes][audio: layer-major, all groups of layer 0, then layer 1, ...][picture records, whole, 0xFF pad]
// Level boundaries fall wherever the byte capacities say, so level 0 (the most robust bit level) holds the control block and
// the first audio bytes. A picture record or audio packet that straddles a failed level is lost on its own (audio concealed,
// records fail their CRC). The sync symbol of the OFDM frame is the modem's known preamble symbol; the superframe counter and
// the service table travel in the control block.
#pragma once
#include "dect2/kaalm/profile.h"
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace dect2::kaalm {

uint16_t crc16(const uint8_t* d, size_t n, uint16_t init = 0xFFFF);   // CRC-16/CCITT-FALSE

constexpr size_t kMetaChunkPayload = 32;
constexpr size_t kPictureChunkBytes = 256;
constexpr size_t kPictureRecordBytes = 2 + 2 + 2 + kPictureChunkBytes + 2;   // id, index, count, data, crc16 = 264
constexpr uint16_t kPictureInfoIndex = 0xFFFF;   // record index carrying the picture info instead of JPEG data

// ---- metadata ----------------------------------------------------------------------------------------------------
// The look a service asks the listener's screen for. Sent only when set; a number this version does not know counts as None.
enum class ServiceTheme : uint8_t { None = 0, Christmas = 1 };
constexpr ServiceTheme serviceThemeOf(int raw) { return raw == (int)ServiceTheme::Christmas ? ServiceTheme::Christmas : ServiceTheme::None; }
struct StationMetadata {
    std::string broadcastName; // the whole station, up to 32 characters (the same on every service)
    std::string stationName;   // the service name, up to 16 characters
    std::string callsign;      // up to 12
    std::string nowPlaying;    // up to 64
    std::string bio;           // the station's bio, up to 500 (the first 255 bytes in item 4, the rest in continuation items)
    std::string serviceBio;    // this service's own bio, up to 500; empty = not sent (wide profiles only: the narrow control block has 4 bits for the item)
    std::string country;       // 2 letters
    std::string language;      // 2 letters
    std::vector<uint32_t> alternateFrequenciesHz;   // up to 8, sent as kHz in 24 bits
    ServiceTheme theme = ServiceTheme::None;        // this service's own
};
enum class MetaItem : uint8_t { BroadcastName = 0, StationName = 1, Callsign = 2, NowPlaying = 3, Bio = 4, CountryLanguage = 5, AltFreq = 6,
                           /* 7..15: the song guide (guide.h) */ ServiceBio = 16,   // 16 and up do not fit the narrow control block's 4 item bits
                           // A bio longer than one item (255 bytes) goes on in these, 255 bytes each, in order; the first item carries the
                           // first 255 bytes, so a receiver that does not know the continuations shows those and skips the rest.
                           BioMore1 = 17, BioMore2 = 18, BioMore3 = 19, ServiceBioMore1 = 20, ServiceBioMore2 = 21, ServiceBioMore3 = 22,
                           Theme = 23 /* one byte, a ServiceTheme: themeSuperframe() */ };
constexpr size_t kBioItemBytes = 255;   // what one item holds (the chunk header's total and offset are 8 bits)
constexpr size_t kBioMaxBytes = 500;    // the longest bio that is sent: item 4 (or 16) plus one continuation (owner: a longer one took minutes to arrive; ids for two more stay reserved)
struct MetaChunk {
    MetaItem item = MetaItem::StationName;
    uint8_t total = 0, offset = 0, len = 0;     // bytes of the item, offset of this chunk, bytes in this chunk (<= 32)
    uint8_t data[kMetaChunkPayload] = {};
};
// Chunks of every item; name and callsign first.
// chunkBytes <= 32 (the narrow ladder sends 8).
std::vector<MetaChunk> metadataChunks(const StationMetadata& m, size_t chunkBytes = kMetaChunkPayload);
struct ControlBlock;
// Receiver-side accumulator: feed chunks, read back the assembled metadata.
class MetadataAssembler {
public:
    void add(const MetaChunk& c);
    // The chunk of a received control block, and the theme: its place in the schedule (themeSuperframe) says it every time, so one that is
    // taken off on air goes away with the next block there.
    void addBlock(const ControlBlock& cb, bool compact);
    StationMetadata metadata() const;
private:
    std::array<std::string, 14> buf_;      // 0..6 the items of the same number, 7 = ServiceBio (16), 8..10 BioMore (17..19), 11..13 ServiceBioMore (20..22)
    std::array<std::vector<bool>, 14> got_;   // which bytes of each buffer have arrived (a continuation counts only when whole)
    ServiceTheme theme_ = ServiceTheme::None;
};

// ---- early copy ------------------------------------------------------------------------------------------------------
// The control block of an early copy (kEarlyCopyFlag) says this in the place of the service name and the callsign, and its metadata chunks are the title
// of song `number` (MetaItem::NowPlaying) and, after every round of it, one chunk of the songs that follow that one (the entries of guide.h). A start is where the song's first sample comes out of the decoder: the superframe whose packets hold it and the 40 ms
// group in it. The newest song that has begun by the end of the superframe's packets is named.
struct EarlyMark {
    uint8_t of = 0;                // the service it is the early copy of
    uint16_t number = 0;           // the song counter (guide.h), 0 none yet
    uint32_t startSf = 0;
    uint8_t startGroup = 0;
    uint16_t seconds = 0;          // its length, 0 unknown
    bool ended = false;            // no song: the list ended at this place, `number` is the turn after the last song
    uint16_t liveNumber = 0;       // the same for the service itself
    uint32_t liveStartSf = 0;
    uint8_t liveStartGroup = 0;
};
// A song of an early copy, or of the service it belongs to: a sender's list of them
struct EarlySong { uint16_t number = 0; uint64_t startGroup = 0; /* 40 ms groups since superframe 0 */ uint16_t seconds = 0; std::string title; bool ended = false; /* EarlyMark::ended */ };

// ---- control block -----------------------------------------------------------------------------------------------
struct ControlBlock {
    uint8_t profile = 0;          // ProfileId
    uint8_t slot = 0, slots = 1;
    uint8_t audioLayers = 0;
    uint8_t audioChannels = 0;    // 1 or 2
    uint32_t superframe = 0;      // counter
    uint32_t utcSeconds = 0;      // UTC at the start of the superframe
    std::string slotName;         // up to 16 characters: service table entry of this slot
    std::string callsign;         // up to 12
    uint16_t pictureBytes = 0;    // bytes of the slot payload holding picture records
    uint8_t rate = 0;             // shared audio space (below): this slot's rate index + 1; 0 = every slot has the channel's rate
    MetaChunk meta;               // one metadata chunk per superframe (len 0 = none)
    // Version of the app that sent the signal (bytes 82-83, from 1.9): 1.9 = major 1, minor 9; 0.0 = an older sender. Receivers before 1.9 never read
    // these bytes (they were zero and only the CRC covers them), so a receiver that cannot decode the rest can still say which version it needs.
    // Full control block only: the compact one has no spare byte.
    uint8_t senderMajor = 0, senderMinor = 0;
    EarlyMark early;              // with kEarlyCopyFlag in audioChannels; slotName and callsign are not sent then
    std::array<uint8_t, kControlBytes> pack() const;                       // with sync word and CRC-16
    static bool unpack(const uint8_t* d, ControlBlock& out);               // false when the sync word or CRC fails
    // Compact form (kCompactControlBytes) of the narrow audio ladder: sync, profile, 24-bit superframe counter, one 8-byte metadata
    // chunk, CRC-16. Slot name, callsign and the time travel as metadata items; slot 0 of 1, mono.
    std::array<uint8_t, kCompactControlBytes> packCompact() const;
    static bool unpackCompact(const uint8_t* d, ControlBlock& out);
};
// This app's own version (KAAL_APP_VERSION, "1.9") as major / minor: what a sender writes into the control block.
void appVersion(uint8_t& major, uint8_t& minor);
// Compact control block (narrow ladder, many-station profiles; no spare byte): the sender's version rides as a metadata chunk of length
// 0 on superframe 1 of every 16. Receivers 1.5 .. 1.8 drop every chunk of length 0 before looking at it, so they never see it.
// Layout: item 15, len 0, total 0x56 ('V'), offset 1 (layout version), data[0] major, data[1] minor, data[2] theme (0 none), data[3-7] zero.
// The metadata schedule runs on its own counter that skips these superframes (metaSuperframe), so every other chunk is only delayed
// (by 1/16), never dropped.
constexpr uint32_t kVersionEvery = 16;
inline bool versionSuperframe(uint32_t sf, uint32_t every = kVersionEvery) { return sf % every == 1; }
inline uint32_t metaSuperframe(uint32_t sf, uint32_t every = kVersionEvery) { return sf - (sf + every - 2) / every; }
MetaChunk versionChunk(uint8_t major, uint8_t minor, ServiceTheme theme = ServiceTheme::None);
// A service with a theme says it on superframe 1 of every 4 (within 10 s at 2.4 s each): MetaItem::Theme in the full control block, the version
// chunk in the compact one, which has no item bits left. The other chunks run on metaSuperframe(sf, kThemeEvery) then: delayed, never dropped.
// Without a theme nothing of this is sent and the signal is the same as before, bit for bit.
constexpr uint32_t kThemeEvery = 4;
inline bool themeSuperframe(uint32_t sf) { return versionSuperframe(sf, kThemeEvery); }
MetaChunk themeChunk(ServiceTheme theme);
bool readVersionChunk(const MetaChunk& c, uint8_t& major, uint8_t& minor);   // false: not a version chunk

// Metadata schedule: the chunk of superframe s. Even superframes cycle the now-playing chunks (each at least every 9.6 s), odd ones
// round-robin over all other chunks (the service table in every control block already repeats slot name and callsign).
// guide (guide.h): when not empty, superframes 2 and 3 of every 4 carry its chunks (cycling) instead of the others; items 7 .. 15 are the guide's.
void scheduleMetadata(const std::vector<MetaChunk>& all, uint32_t superframe, ControlBlock& cb, const std::vector<MetaChunk>& guide = {});
// Narrow ladder schedule: name, callsign and country every other superframe (so the station is named within two superframes), the
// rest cycling now-playing and the other items.
// guide: when not empty, superframes 3 and 7 of every 8 carry its chunks (cycling).
void scheduleMetadataCompact(const std::vector<MetaChunk>& all, uint32_t superframe, ControlBlock& cb, const std::vector<MetaChunk>& guide = {});

// ---- pictures ----------------------------------------------------------------------------------------------------
struct Picture {
    uint16_t id = 0;
    std::string title;          // up to 64
    std::string linkText;       // up to 64
    uint8_t contentType = 0;    // 0 = JPEG
    uint8_t displaySeconds = 0; // display time (4 bits used)
    std::vector<uint8_t> data;  // JPEG bytes
    uint8_t owner = 0;          // 0 = the whole station, 1 .. = that service
    bool often = false;         // not sent: its records go out after every kOftenEvery records of the others (small and wanted at once: an alert)
};
constexpr size_t kOftenEvery = 4;
// Carousel records of all pictures in repeat order: per picture one info record then ceil(size / 256) data records.
std::vector<std::array<uint8_t, kPictureRecordBytes>> pictureRecords(const std::vector<Picture>& pics);
struct PictureRecord { uint16_t id = 0, index = 0, count = 0; std::array<uint8_t, kPictureChunkBytes> data{}; };
bool parsePictureRecord(const uint8_t* d, PictureRecord& out);   // false on CRC failure
// Record layout (264 bytes, big endian): [0-1] picture id, [2-3] record index, [4-5] chunk count of the picture, [6-261] 256 data
// bytes, [262-263] CRC-16/CCITT-FALSE of bytes 0-261. Data records have index 0..count-1 (the last one zero padded to 256 bytes).
// The picture info record has index 0xFFFF (kPictureInfoIndex) and, in its data area: [6-69] title (zero padded, 64), [70-133] link
// text (64), [134] content type (0 = JPEG), [135] display seconds (4 bits), [136-139] size of the picture in bytes (32 bit), [140]
// owner (0 = station, 1.. = service); the rest is zero. The carousel repeats info, chunk 0 .. count-1 per picture, the generator rotating through them over superframes.
// Receiver-side accumulator: feed raw 264-byte records (those failing the CRC are ignored), read back complete pictures. A change of
// chunk count or size for a known id restarts that picture.
class PictureAssembler {
public:
    // Returns true when this record completed a picture.
    bool addRecord(const uint8_t* rec);
    size_t completeCount() const { return completions_; }   // pictures completed so far: it grows with every new one (the list itself keeps the newest kKeep)
    // Pictures in the order they completed, the newest kKeep only; data = exactly `size` JPEG bytes.
    static constexpr size_t kKeep = 64;
    std::vector<Picture> pictures() const;
private:
    struct Entry {
        bool haveInfo = false;
        Picture pic;
        uint32_t size = 0;
        uint16_t count = 0;
        std::vector<std::array<uint8_t, kPictureChunkBytes>> chunks;
        std::vector<uint8_t> have;
        int got = 0;
        bool complete() const { return haveInfo && count > 0 && got == (int)count; }
    };
    std::vector<std::pair<uint16_t, Entry>> e_;
    std::vector<uint16_t> done_;
    size_t completions_ = 0;
    Entry& entry(uint16_t id);
    void forget(uint16_t id);
};

// ---- slot payload ------------------------------------------------------------------------------------------------
struct SlotPayloadLayout {
    size_t total = 0;          // payload bytes (sum of level capacities)
    size_t controlOff = 0, audioOff = 0, audioBytes = 0, pictureOff = 0, pictureBytes = 0;   // pictureBytes = whole records that fit
    bool fits = false;         // control + audio fit
    // strict = true: every audio layer (all groups, layer-major) and the control block lie entirely inside one level, base layer
    // in level 0 with the control block; layerOff[l] is the payload offset of layer l. Padding (0xFF) fills the rest of a level.
    // strict = false (the profile's levels are too small for that): layers follow each other from audioOff and may straddle levels.
    bool strict = false;
    size_t layerOff[kMaxLevels + 4] = {};
    size_t layerLen[kMaxLevels + 4] = {};   // bytes of layer l: groups x layerBytes
    std::vector<size_t> pictureRecOff;      // payload offset of every whole picture record (each inside one level)
};
SlotPayloadLayout slotPayloadLayout(const BroadcastProfile& p, const SlotBudget& b);
// The bytes of a slot's first level that a receiver can often predict: the control block and the picture records, wherever a service of any rate has them.
struct ByteRange;
std::vector<ByteRange> predictableBytes(const BroadcastProfile& p, const SlotBudget& b);
// ---- services with different rates --------------------------------------------------------------------------------------
// The services of a channel can take different audio rates: their audio then lies in one shared space, made of what every slot has
// between its control block and its picture records, in slot order. Service 0's audio comes first, then service 1's, and so on.
// Each slot's control block says the rate of its own service. Only width variants with two or more slots can do this.
bool canShareRates(const BroadcastProfile& p);
// Bytes of the shared space inside this slot (it starts at p.controlBytes()); the picture records take the end of the payload.
size_t sharedAudioBytes(const BroadcastProfile& p, const SlotBudget& b);
std::vector<size_t> sharedPictureOffsets(const BroadcastProfile& p, const SlotBudget& b);
// The rate index of an audio rate a shared channel can carry (32, 24, 16, 8, 4, 2, 1 kbit/s), or -1.
int shareRateIndex(int kbps);
// The profile whose codec a service of that rate index uses on this channel.
const BroadcastProfile& rateProfile(const BroadcastProfile& channel, int rateIndex);
// Audio bytes one superframe of this channel needs for a service of that rate index.
size_t rateAudioBytes(const BroadcastProfile& channel, int rateIndex);
// Whether these rates (kbit/s, one per slot) fit the channel together.
bool ratesFit(const BroadcastProfile& p, const std::vector<int>& kbps);

// Cut a payload into per-level byte vectors (level capacities of the budget) and back.
std::vector<std::vector<uint8_t>> splitIntoLevels(const std::vector<uint8_t>& payload, const SlotBudget& b);
std::vector<uint8_t> joinLevels(const std::vector<std::vector<uint8_t>>& levels);
// Audio packets in layer-major order <-> groups[g][layer].
std::vector<uint8_t> packAudio(const std::vector<std::vector<Packet>>& groups, int layers);
void unpackAudio(const uint8_t* d, size_t n, const ProfileInfo& info, int layers, int groups, std::vector<std::vector<Packet>>& out);

}  // namespace dect2::kaalm
