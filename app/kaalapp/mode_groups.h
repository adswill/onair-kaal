// The kinds of signal, grouped in plain words. Both the Broadcast tab (Signal page) and the Listen tab (Mode) draw from this one table,
// so a new mode is added here only. rxMode is the saved listen mode (auto_rx setMode, never renumber); txKind is the TxKind value, -1 = not on
// that tab. txText is the radio button's description on the Broadcast tab.
#pragma once

namespace kaalapp {

struct ModeEntry { const char* name; int rxMode; int txKind; const char* txText; };
struct ModeGroup { const char* title; const ModeEntry* modes; int count; };

constexpr int kRxModeAutomatic = 0;

inline constexpr ModeEntry kMusicModes[] = {
    {"KAAL-M", 1, 0, "KAAL-M (digital, best quality, this app receives it)"},
    {"KAAL-AM", 2, 1, "KAAL-AM (any AM radio plays it, stereo, text and pictures in this app)"},
    {"KAAN-AM stereo", 17, 17, "KAAN-AM stereo (any AM radio plays it in mono, this app in stereo)"},
    {"USB", -1, 2, "USB (any USB radio plays it, to 11.75 kHz)"},
    {"KAAL-FM", 3, 3, "KAAL-FM (any FM radio plays service 1, this app all three)"},
    {"KAAN", 4, 4, "KAAN (analog, sounds like noise on other radios, this app plays it)"},
    {"KAAN stereo", 5, 6, "KAAN stereo (analog stereo to 15 kHz, the music shows on the waterfall, this app plays it)"},
};
inline constexpr ModeEntry kVideoModes[] = {
    {"KAAN-TV", 6, 7, "KAAN-TV (analog television with sound, 470 kHz wide, this app shows it)"},
    {"KAVL", 14, 14, "KAVL (digital video with sound, up to 1080p30 in a narrow channel, this app shows it)"},
#ifdef KAAL_HAVE_KAHY
    {"KAHY-TV", 15, 15, "KAHY-TV (digital video with sound, 470 kHz wide, keeps going where analog TV turns to snow, this app shows it)"},
#endif
};
inline constexpr ModeEntry kVoiceModes[] = {
    {"KAAL-Lite", 11, 11, "KAAL-Lite (voice and text in one SSB channel)"},
    {"KAMS", 8, 8, "KAMS (text chat, 2.5 kHz wide, no sound)"},
    {"KAAN-Voice", 16, 16, "KAAN-Voice (speech in a 2.7 kHz channel, clearer than SSB on bad shortwave, this app plays it)"},
    {"KACW", 12, 12, "KACW (Morse, Ear or Machine text, any USB radio hears it)"},
};
inline constexpr ModeEntry kDataModes[] = {
    {"KAAL-HF", 7, 5, "KAAL-HF (messages and files over short wave, no sound)"},
    {"KASI", 13, 13, "KASI (a picture in one voice channel, 2.7 kHz, no sound)"},
    {"KASA", 10, 10, "KASA (values and a picture from a satellite or balloon, no sound)"},
    {"KAPS", 9, 9, "KAPS (your position and a short text, a tiny signal that travels far)"},
};

inline constexpr ModeGroup kModeGroups[] = {
    {"Music and radio", kMusicModes, (int)(sizeof kMusicModes / sizeof kMusicModes[0])},
    {"Video", kVideoModes, (int)(sizeof kVideoModes / sizeof kVideoModes[0])},
    {"Voice and chat", kVoiceModes, (int)(sizeof kVoiceModes / sizeof kVoiceModes[0])},
    {"Messages, pictures and data", kDataModes, (int)(sizeof kDataModes / sizeof kDataModes[0])},
};
constexpr int kModeGroupCount = (int)(sizeof kModeGroups / sizeof kModeGroups[0]);

// The entry with this saved listen mode, or null (Automatic and unknown values).
inline const ModeEntry* modeByRx(int rxMode) {
    for (const ModeGroup& g : kModeGroups) for (int i = 0; i < g.count; i++) if (g.modes[i].rxMode == rxMode) return &g.modes[i];
    return nullptr;
}
inline const ModeEntry* modeByTx(int txKind) {
    for (const ModeGroup& g : kModeGroups) for (int i = 0; i < g.count; i++) if (g.modes[i].txKind == txKind) return &g.modes[i];
    return nullptr;
}

}   // namespace kaalapp
