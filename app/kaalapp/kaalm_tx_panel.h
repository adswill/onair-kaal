// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// onair-kaal: the state of the Broadcast tab and what the window (kaalm_tx_ui.cpp) and the API (api_run.cpp) both do with it. Window thread only.
#pragma once
#include "api_song.h"
#include "app_state.h"
#include "data_link.h"
#include "kaalm_tx.h"
#include "kaalm_tx_settings.h"
#include "live_audio_source.h"
#include "now_playing.h"
#include "picture_prep.h"
#include "playlist_source.h"
#include "web_source.h"
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace kaalapp {

// What Start would send with "Let listeners skip songs" as it is set, and the choices of the Signal tab with it. While on air: what is being sent.
struct SendPlan {
    std::string key;                        // the settings it was made from
    KaalmEarlyFit fit;
    std::vector<KaalmRow> rows, anyLinkRows;   // the second without the link rate, for the remote control
    std::vector<KaalmLevelChoice> levels;
    bool pool = false;                      // the services share one pool of bytes (kaalmPoolFits, and the setting is on)
};

struct Panel {
    SendPlan plan;   // ask planNow() for it
    std::string fileChecked, fileError;   // the file last read from disk, and what was wrong with it
    KaalmTxSettings set;
    KaalmTxController ctl;
    PictureSet pics;
    std::string savedPics;   // the picture set as it was last read or written
    std::shared_ptr<PlaylistSource> pl[kKaalmStationSlots];   // the song lists of the run in progress (kept for Previous / Skip and the track display)
    std::string msg, saved;
    bool loaded = false;
    std::function<std::unique_ptr<dect2::TxSink>()> sinkOverride;   // KA Link: the IQ goes to OnAir instead of SimTX (the next start only) ...
    double sinkRate = 0;                                            // ... at this sample rate
    int linkKindWas = -1;   // KA Link broadcast on air: the kind the page had before
    bool restart = false;   // a remote change that needs the broadcast started again
    std::shared_ptr<TypedText> typedBio[kKaalmStationSlots];   // each service's own bio, live
    std::shared_ptr<std::atomic<int>> theme[kKaalmStationSlots];   // ... and its theme
    std::shared_ptr<TypedNow> typed[kKaalmStationSlots];   // the typed now-playing text and file of each service, live
    std::shared_ptr<ApiSong> api[kKaalmStationSlots];   // what a script says is playing
    std::shared_ptr<WebStreamSource> web[kKaalmStationSlots];   // the web streams of the run in progress
    std::unique_ptr<DataInput> dataIn[kKaalmStationSlots];   // the ports of the data services of the run in progress
    std::shared_ptr<LiveAudioSource> mic;   // the presenter's microphone, when switched on
    bool wantMic = false;
    std::unique_ptr<NowPlayingFeed> feed;   // station A's song information from this computer's player or a Spotify account
    SpotifyLogin login;
    bool loginTaken = true;
    std::string loginMsg;
    bool talkHeld = false;                  // "Hold to talk" is down in this frame
    bool talkRemote = false;                // /api/talk opened the microphone ...
    std::chrono::steady_clock::time_point talkUntil{};   // ... until then; zero: until it is closed
};

Panel& panel(AppState& s);                          // loaded on first use
void startMusic(AppState& s, Panel& P);             // Panel::msg says why when nothing runs after it
void applyLive(AppState& s, Panel& P);              // hands edits to the running broadcast
void saveTxSettings(Panel& P);
void updateSendFile(Panel& P);                      // Panel::fileError says what is wrong with the file
void updateFeed(Panel& P);                          // the song information of service 1, and a finished Spotify sign-in
const SendPlan& planNow(const AppState& s, Panel& P, bool fresh = false);   // fresh: for the settings as they are, also while on air
const dect2::kaalm::BroadcastProfile& signalNow(const KaalmTxSettings& k);  // the signal that Start sends with these settings ...
const dect2::kaalm::BroadcastProfile& signalSent(const AppState& s, Panel& P);   // ... with room for the early copies
int serviceKbps(const KaalmTxSettings& k, const SlotConfig& sc);
double linkRateNow(const AppState& s, Panel& P);
double linkRateNeeded(const AppState& s, Panel& P);   // the SimTX rate the chosen signal needs
bool fmServiceOn(const AppState& s, const Panel& P, int i);
std::string skipReason(const std::string& refusal);
// The narrowest signal for this many services that holds the bit rates they ask for (put in rates); nullptr when there is none.
const dect2::kaalm::BroadcastProfile* widerSignal(const AppState& s, const KaalmTxSettings& k, std::vector<int>& rates);
void useWiderSignal(AppState& s, KaalmTxSettings& k, const dect2::kaalm::BroadcastProfile& p, const std::vector<int>& rates);

// The Radio tab (rig_ui.cpp) asks about the signal Broadcast would send.
struct RigSignal { bool audioBand = false, onAir = false; double widthHz = 0, centreHz = 0; float peak = 0; };
double linkWidthFor(const AppState& s, Panel& P);        // how wide the link has to be (twice the top edge for a signal in the audio band)
RigSignal rigSignalNow(const AppState& s, Panel& P);     // width, audio centre (above the dial), peak, on air

// live_audio_ui.cpp: the live input of each service
LiveAudioSource& liveInput(int station);
void stopLiveInput(int station);
std::string liveInputDevice(int station);
const LiveSettings& liveInputSettings(int station);
bool setLiveInputSettings(AppState& s, int station, const LiveSettings& k, std::string& err);   // used and saved at once; false: the new device does not open

// ui.cpp: "Test connection"
int linkTestState();          // 1 SimTX was found, 2 it was not, 0 not tested
bool linkTestRunning();
void startLinkTest(const LinkConfig& l);

}  // namespace kaalapp
