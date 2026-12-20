/* SPDX-License-Identifier: LicenseRef-KAVA
 * Copyright (C) 2026 Kristijonas Adomaitis. All rights reserved.
 *
 * KAVA audio codec, public C interface: the KM2 layered music codec, music version 4, the KV4 voice codec and the two legacy KAAL
 * voice codecs.
 *
 * Rules for every function: no C++ types or exceptions cross this boundary. Handles are opaque; create returns NULL on failure,
 * destroy accepts NULL. A handle may be used by one thread at a time. Functions returning int give KAVA_OK (0) or a value >= 0
 * on success and a negative KAVA_ERR_* code on failure.
 */
#ifndef KAVA_H
#define KAVA_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Changes whenever a struct, a function signature or a bit stream changes. Check kava_abi_version() == KAVA_ABI_VERSION at start. */
#define KAVA_ABI_VERSION 3
int kava_abi_version(void);

#define KAVA_OK 0
#define KAVA_ERR_ARG (-1)       /* null pointer, bad config or value out of range */
#define KAVA_ERR_INTERNAL (-2)  /* out of memory or another internal failure */
#define KAVA_ERR_BUFFER (-3)    /* output buffer too small */
#define KAVA_ERR_UNAVAILABLE (-4) /* this build of the library only receives: it has no encoders */

/* 1: the full library. 0: the receive-only library (kava_rx). There every *_encoder_create and kava_music_encode return NULL and the
 * other encoding functions that return int give KAVA_ERR_UNAVAILABLE. Everything else is the same. */
int kava_has_encoders(void);

/* ---------------------------------------------------------------- music (KM2) ------------------------------------------------ */
/* One group is 40 ms. Layer k of a group is one packet of exactly layer_bytes[k] bytes; more layers refine the sound. */
#define KAVA_MUSIC_MAX_LAYERS 6
#define KAVA_MUSIC_PROFILE_STD 0
#define KAVA_MUSIC_PROFILE_HI 1
#define KAVA_MUSIC_NUM_TABLES 19 /* layer table ids are 1 .. 19 */

typedef struct kava_music_config {
    int32_t profile;       /* KAVA_MUSIC_PROFILE_* */
    int32_t channels;      /* 1 or 2 */
    int32_t internal_rate; /* 24000 or 32000; 8000 / 6000 for the narrowest tables */
    int32_t io_rate;       /* sample rate of the PCM going in and out */
    int32_t num_layers_override; /* > 0: use the two arrays below instead of the profile's table */
    int32_t layer_bytes_override[KAVA_MUSIC_MAX_LAYERS];   /* bytes per 40 ms */
    int32_t layer_hi_band_override[KAVA_MUSIC_MAX_LAYERS]; /* top band of each layer, 0 = the profile's value */
    int32_t band_limit;  /* > 0: only the first band_limit bands exist */
    int32_t voice_core;  /* 0/1: one layer carrying the voice codec */
    int32_t long_blocks; /* 0/1: long transform (tables 12-19) */
    int32_t version;     /* 0: first bit stream, 2: better coefficient coding, 3: as 2 and stereo layers share their bytes */
    int32_t share_groups; /* version 2: > 1 = this many groups share their bytes and decode together (max 128) */
} kava_music_config;

typedef struct kava_music_info {
    int32_t num_layers;
    int32_t layer_bytes[KAVA_MUSIC_MAX_LAYERS];
    int32_t layer_hi_band[KAVA_MUSIC_MAX_LAYERS];
    int32_t num_bands;
    int32_t block_n; /* long MDCT hop (20 ms) */
    int32_t short_n;
    int32_t group_bytes; /* all layers; one byte per 40 ms = 0.2 kbit/s */
} kava_music_info;

/* Defaults: Std profile, stereo, 24000 internal, 48000 io, no overrides. */
void kava_music_config_init(kava_music_config* c);
/* Layered table with a 28 byte base layer and total_bytes per 40 ms over three layers (usual values: 120 and 40). */
int kava_music_layered_base28(kava_music_config* c, int total_bytes, int top_band);
/* Applies layer table 1 .. 19. KAVA_ERR_ARG (config untouched) for an unknown id. */
int kava_music_apply_layer_table(kava_music_config* c, int table_id);
int kava_music_layer_table_bytes(int table_id); /* 0 for an unknown id */
int kava_music_config_valid(const kava_music_config* c); /* 1 or 0 */
/* Layer count, layer sizes and top bands of a config. */
int kava_music_get_info(const kava_music_config* c, kava_music_info* out);

typedef struct kava_music_encoder kava_music_encoder;
typedef struct kava_music_groups kava_music_groups; /* the packets of one encode call */
kava_music_encoder* kava_music_encoder_create(const kava_music_config* c);
void kava_music_encoder_destroy(kava_music_encoder* e);
/* pcm: n_values interleaved samples in [-1,1] at io_rate (frames * channels). Encodes the whole buffer; NULL on failure. */
kava_music_groups* kava_music_encode(kava_music_encoder* e, const float* pcm, size_t n_values);
size_t kava_music_groups_count(const kava_music_groups* g);
/* Packet of one layer of one group, valid until the groups object is destroyed. NULL (and *len 0) when out of range. */
const uint8_t* kava_music_groups_packet(const kava_music_groups* g, size_t group, int layer, size_t* len);
void kava_music_groups_destroy(kava_music_groups* g);

typedef struct kava_music_decoder kava_music_decoder;
/* num_frames: samples per channel to emit in total, -1 = everything decoded. */
kava_music_decoder* kava_music_decoder_create(const kava_music_config* c, long long num_frames);
void kava_music_decoder_destroy(kava_music_decoder* d);
/* Decodes one group. layers[k] / sizes[k] is the packet of layer k; NULL or size 0 means that layer was lost (layers above it
 * are then ignored; without layer 0 the group is concealed). n_layers 0 conceals a whole group. */
int kava_music_decode_group(kava_music_decoder* d, const uint8_t* const* layers, const size_t* sizes, int n_layers);
/* Flushes the tail at the end of a stream. */
int kava_music_decoder_finish(kava_music_decoder* d);
/* Decoded interleaved values waiting to be read. */
size_t kava_music_decoder_available(const kava_music_decoder* d);
/* Moves up to cap values into out and returns how many. */
size_t kava_music_decoder_read(kava_music_decoder* d, float* out, size_t cap);

/* ---------------------------------------------------------------- music, version 4 ------------------------------------------- */
/* Stereo music at 4, 8, 16 or 32 kbit/s, and at 72 or 128 kbit/s with the full band up to 20 kHz. Sound is always 48 kHz stereo, interleaved float, full scale [-1,1]. Counts called "frames"
 * are samples per channel (a frame is 2 floats). Every packet has the same size for its bitrate and stands for 65280 frames (1.36 s).
 * Packets must be given to the decoder in order; packets and bitrates are not interchangeable with the music codec above. */
#define KAVA_MUSIC4_SAMPLE_RATE 48000
#define KAVA_MUSIC4_CHANNELS 2
#define KAVA_MUSIC4_PACKET_FRAMES 65280
#define KAVA_MUSIC4_MAX_PACKET_BYTES 21760
#define KAVA_MUSIC4_NUM_RATES 6
/* 2 kbit/s, packets of 340 bytes: only a backup sent beside a full packet inside a radio signal, not a bitrate for a station. Encoder,
 * decoder, kava_music4_packet_bytes and kava_music4_delay_frames take it; kava_music4_rate does not list it and it has no table number.
 * Its packet n stands for the same frames as packet n of every other bitrate, and the delay is the same. */
#define KAVA_MUSIC4_BACKUP_KBIT 2

int kava_music4_rate(int index);            /* the supported bitrates in kbit/s, index 0 .. KAVA_MUSIC4_NUM_RATES - 1; 0 past the end */
size_t kava_music4_packet_bytes(int kbit);  /* 680, 1360, 2720, 5440, 12240 or 21760, 340 for the backup; 0 for anything else */
/* One number that names the codec and the bitrate, for a container that carries both codecs. 1 .. KAVA_MUSIC_NUM_TABLES are the layer
 * tables of the music codec above, 20 .. 25 are version 4. */
int kava_music4_table_id(int kbit);         /* 20 .. 25; 0 for a bitrate version 4 does not have */
int kava_music4_rate_of_table(int table_id); /* 4, 8, 16, 32, 72 or 128; 0: not version 4 (use kava_music_apply_layer_table) */
/* Live use: a frame that goes into the encoder comes out of the decoder at most this many frames later, when sound is pushed in small
 * pieces and packets are decoded at once. The time a channel needs to send a packet comes on top. The decoded sound itself is not
 * shifted: its frame n is frame n of the original. 0 for a bitrate version 4 does not have. */
size_t kava_music4_delay_frames(int kbit);

typedef struct kava_music4_encoder kava_music4_encoder;
kava_music4_encoder* kava_music4_encoder_create(int kbit); /* NULL for an unknown bitrate */
void kava_music4_encoder_destroy(kava_music4_encoder* e);
/* Takes any number of frames. The packets do not depend on how the sound is cut into pieces. A packet takes a while to make, so a live
 * program should call this from a thread of its own. Values beyond +-1.5 are clipped, values that are not numbers count as silence.
 * After KAVA_ERR_INTERNAL only destroy is useful. */
int kava_music4_encoder_push(kava_music4_encoder* e, const float* pcm, size_t frames);
/* End of the sound: makes the remaining packets. The next push starts a new piece of sound; packets not pulled yet stay. */
int kava_music4_encoder_finish(kava_music4_encoder* e);
size_t kava_music4_encoder_available(const kava_music4_encoder* e); /* packets ready to be pulled */
/* Copies the oldest ready packet to out and its size to *len. Returns 1, or 0 (and *len 0) when none is ready. cap must be at least
 * kava_music4_packet_bytes(). */
int kava_music4_encoder_pull(kava_music4_encoder* e, uint8_t* out, size_t cap, size_t* len);

/* A station whose services (2 to 8, one bitrate) share one pool of bytes: pool_bytes for each packet time (1.36 s), shared anew every time:
 * a service that is busy at the moment gets more, a quiet one less. So a pool smaller than the services' packets together sounds as good
 * (three 72 kbit/s services in 85 % of their bytes). Each packet has its own size, KAVA_MUSIC4_POOL_MIN_BYTES .. KAVA_MUSIC4_POOL_MAX_BYTES;
 * the container must carry it. Decode them with kava_music4_decoder_create_shared(). About twice the work of separate encoders. */
#define KAVA_MUSIC4_POOL_MIN_BYTES 340
#define KAVA_MUSIC4_POOL_MAX_BYTES 43520
#define KAVA_MUSIC4_POOL_MAX_SERVICES 8
typedef struct kava_music4_pool kava_music4_pool;
kava_music4_pool* kava_music4_pool_create(int kbit, int services, size_t pool_bytes);   /* NULL: unknown bitrate, 2..8 services, a pool under 340 per service */
void kava_music4_pool_destroy(kava_music4_pool* p);
/* pcm[i]: service i's sound, frames frames each (the same for all), as kava_music4_encoder_push. */
int kava_music4_pool_push(kava_music4_pool* p, const float* const* pcm, size_t frames);
int kava_music4_pool_finish(kava_music4_pool* p);
size_t kava_music4_pool_available(const kava_music4_pool* p);   /* packet sets ready: one packet of every service */
/* The oldest set: service i's packet to out[i] (cap bytes each, at least KAVA_MUSIC4_POOL_MAX_BYTES) and its size to len[i]. 1, or 0 when none is ready. */
int kava_music4_pool_pull(kava_music4_pool* p, uint8_t* const* out, size_t cap, size_t* len);

typedef struct kava_music4_decoder kava_music4_decoder;
kava_music4_decoder* kava_music4_decoder_create(int kbit); /* NULL for an unknown bitrate */
/* The same for the packets of a shared pool: any size from KAVA_MUSIC4_POOL_MIN_BYTES to KAVA_MUSIC4_POOL_MAX_BYTES. */
kava_music4_decoder* kava_music4_decoder_create_shared(int kbit);
void kava_music4_decoder_destroy(kava_music4_decoder* d);
/* One packet. The first one gives no sound yet, every later one gives the sound of the packet before it. KAVA_ERR_ARG for a wrong size:
 * nothing has changed, call kava_music4_decoder_lost for it. A damaged packet is safe, but damage is not always noticed: check packets
 * on the way and report damaged ones as lost. */
int kava_music4_decode(kava_music4_decoder* d, const uint8_t* packet, size_t len);
/* In place of a packet that never came or is damaged; the gap is covered. Nothing happens before the first good packet. */
int kava_music4_decoder_lost(kava_music4_decoder* d);
/* End of the stream: gives the sound of the last packet, so there are KAVA_MUSIC4_PACKET_FRAMES frames for every packet. That is a little
 * longer than the original. The next packet starts a new stream; sound not read yet stays. */
int kava_music4_decoder_finish(kava_music4_decoder* d);
size_t kava_music4_decoder_available(const kava_music4_decoder* d); /* frames ready to be read */
/* Moves up to cap frames (2 * cap floats) into out and returns how many. */
size_t kava_music4_decoder_read(kava_music4_decoder* d, float* out, size_t cap);

/* ---------------------------------------------------------------- voice (KV4) ------------------------------------------------ */
#define KAVA_VOICE_K4_8 0
#define KAVA_VOICE_K6_0 1
#define KAVA_VOICE_K8_0 2
#define KAVA_VOICE_HQ12 3
#define KAVA_VOICE_HQ16 4
#define KAVA_VOICE_K3_2 5
#define KAVA_VOICE_K1_2 6 /* 48 bits per 40 ms frame (frame_ms 40 only), parametric */
#define KAVA_VOICE_K2_4 7 /* 96 bits per 40 ms frame (frame_ms 40 only), parametric, clearer than K1_2 */

#define KAVA_VOICE_SPEECH 0
#define KAVA_VOICE_SID 1
#define KAVA_VOICE_NO_DATA 2

/* Damaged importance classes, from the container's per-class checks. */
#define KAVA_VOICE_BAD_A 1u
#define KAVA_VOICE_BAD_B 2u
#define KAVA_VOICE_BAD_C 4u

typedef struct kava_voice_config {
    int32_t sample_rate; /* 8000 or 16000 */
    int32_t frame_ms;    /* 20 or 40 */
    int32_t profile;     /* KAVA_VOICE_K* / HQ* */
    int32_t payload_bits; /* 0: the profile's budget */
    int32_t dtx;
    int32_t noise_suppress;
    int32_t postfilter;
    int32_t enhance; /* -1 auto, 0 off, 1 on */
    uint32_t enhance_stages;
    int32_t in_band_type; /* fixed-size containers: the first bit tells speech from SID */
} kava_voice_config;

typedef struct kava_voice_info {
    int32_t frame_samples;
    int32_t payload_bits, payload_bytes;
    int32_t sid_bits, sid_bytes;
    int32_t class_bits[3];
    int32_t pad_bits;
    int32_t delay_samples;
} kava_voice_info;

/* Defaults: 16000 Hz, 20 ms, 6.0 kbit/s, DTX and postfilter on, enhancer auto. */
void kava_voice_config_init(kava_voice_config* c);
int kava_voice_config_valid(const kava_voice_config* c); /* 1 or 0 */
/* Profile info of a configuration. */
int kava_voice_get_info(const kava_voice_config* c, kava_voice_info* out);
int kava_voice_profile_bits(int profile);          /* speech bits per 20 ms, 0 for an unknown profile */
const char* kava_voice_profile_name(int profile);  /* "6.0" etc, "" for an unknown profile */
/* The frame type a payload length stands for (a KAVA_VOICE_* type), or KAVA_ERR_ARG for any other length. */
int kava_voice_type_of_length(const kava_voice_config* c, size_t nbytes);

typedef struct kava_voice_encoder kava_voice_encoder;
kava_voice_encoder* kava_voice_encoder_create(const kava_voice_config* c);
void kava_voice_encoder_destroy(kava_voice_encoder* e);
void kava_voice_encoder_reset(kava_voice_encoder* e);
/* pcm: frame_samples samples. Writes the frame to out (*len bytes, 0 for NO_DATA) and returns its type. cap must be at least
 * max(payload_bytes, sid_bytes). */
int kava_voice_encode(kava_voice_encoder* e, const int16_t* pcm, uint8_t* out, size_t cap, size_t* len);

typedef struct kava_voice_decoder kava_voice_decoder;
kava_voice_decoder* kava_voice_decoder_create(const kava_voice_config* c);
void kava_voice_decoder_destroy(kava_voice_decoder* d);
void kava_voice_decoder_reset(kava_voice_decoder* d);
/* Writes frame_samples samples to pcm. type SPEECH with data NULL is a lost frame (concealed); type NO_DATA gives comfort noise.
 * bad_classes: 0 or a mask of KAVA_VOICE_BAD_*. */
int kava_voice_decode(kava_voice_decoder* d, int type, const uint8_t* data, size_t nbytes, int16_t* pcm, uint32_t bad_classes);

/* ---------------------------------------------------------------- legacy KAAL codecs ----------------------------------------- */
/* 16 kHz mono, 20 ms frames of 320 samples. Bits are one per byte (0 or 1). Decoder output lags by 320 samples. */
#define KAVA_LEGACY_FRAME 320
#define KAVA_LEGACY_DELAY 320
#define KAVA_LEGACY_V1_BITS 320
#define KAVA_LEGACY_V3_MAX_BITS 640

/* Version 1 (16 kbit/s). encode writes kava_legacy_v1_encoded_bits(n) bytes: (ceil(n / 320) + 1) frames. */
size_t kava_legacy_v1_encoded_bits(size_t n_samples);
int kava_legacy_v1_encode(const int16_t* pcm, size_t n_samples, uint8_t* bits, size_t cap);
typedef struct kava_legacy_v1_decoder kava_legacy_v1_decoder;
kava_legacy_v1_decoder* kava_legacy_v1_decoder_create(void);
void kava_legacy_v1_decoder_destroy(kava_legacy_v1_decoder* d);
void kava_legacy_v1_decoder_reset(kava_legacy_v1_decoder* d);
/* bits: 320 bytes, or NULL for a lost frame. pcm receives 320 samples. */
int kava_legacy_v1_decoder_push(kava_legacy_v1_decoder* d, const uint8_t* bits, int16_t* pcm);

/* Version 3: 12, 16, 24 or 32 kbit/s. */
int kava_legacy_v3_valid_bitrate(int kbit); /* 1 or 0 */
size_t kava_legacy_v3_frame_bits(int kbit); /* 0 for an invalid bitrate */
/* The bitrate named by the first two bits of a frame (reads bits[0] and bits[1]). */
int kava_legacy_v3_bitrate_of_header(const uint8_t* bits);
size_t kava_legacy_v3_encoded_bits(int kbit, size_t n_samples);
int kava_legacy_v3_encode(int kbit, const int16_t* pcm, size_t n_samples, uint8_t* bits, size_t cap);
typedef struct kava_legacy_v3_decoder kava_legacy_v3_decoder;
/* kbit 0 accepts any profile. */
kava_legacy_v3_decoder* kava_legacy_v3_decoder_create(int kbit);
void kava_legacy_v3_decoder_destroy(kava_legacy_v3_decoder* d);
void kava_legacy_v3_decoder_reset(kava_legacy_v3_decoder* d);
/* bits: nbits bytes, or NULL for a lost frame. pcm receives 320 samples. Returns the frame's bitrate, 0 when it was concealed. */
int kava_legacy_v3_decoder_push(kava_legacy_v3_decoder* d, const uint8_t* bits, size_t nbits, int16_t* pcm);

#ifdef __cplusplus
}
#endif
#endif
