// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// The "On air" panel of the Receive tab of onair-kaal: picture, station, now playing, quality, signal, volume, mute, record. English only.
#pragma once
#include "station_view.h"
#include "kacw_lane.h"
#include "kasi_lane.h"
#include "kavl_lane.h"
#include <vector>

struct GLFWwindow;
namespace gfx { struct Backend; }
namespace kaalapp {

class AutoReceiver;
struct AutoView;
namespace overview { struct Row; }

struct OnAirIO { float volume = 0.8f; bool muted = false, record = false; const std::vector<overview::Row>* rows = nullptr; };   // rows: the channel overview
struct OnAirOut { bool volumeChanged = false, mutedChanged = false, recordChanged = false, skip = false, backToLive = false; int pickStation = -1, pickStationId = -1; };   // a channel was clicked: its slot, and its station (multi receiver; -1: the single one)

void kaalmRxSetBackend(gfx::Backend* b);                 // for the picture texture
void kaalmRxDemoStop();                                  // ends the demo threads (called at exit)
AutoReceiver* kaalmRxDemo();                             // with ONAIR_KAALM_DEMO set: a receiver fed with a synthetic broadcast (screenshots), else null
void kaalmRxDemoSkip(AutoView& v);                       // the demo with a skip state on it (screenshots)
std::vector<StationView> kaalmRxDemoStations();          // the demo as tuned stations: one signal, or two (four channels) with ONAIR_KAALM_DEMO=4; empty without the demo
void setPicture(const unsigned char* rgba, int w, int h);   // the picture area (null: the placeholder)
void drawSignalLine(const AutoView& v, bool on);        // one line under the spectrum: locked / searching, quality, signalText(), "You have M dB"
void drawOnAir(const AutoView& v, OnAirIO& io, OnAirOut& out);   // what is playing: cover, title, progress, lyrics (nothing while searching)
void drawKasaReceived(const KasaView& k);                          // KASA: values, the picture so far and which pieces came (nothing when nothing came)
void drawKasiReceived(const KasiView& k);                         // KASI: the pictures heard, newest first, with callsign, size and signal; Save picture
void drawKavlReceived(const KavlView& k, gfx::Backend* backend, GLFWwindow* window, float maxW = 640.f, float maxH = 1e9f);                         // KAVL: the newest picture, the station and the lost packets
void drawKacwReceived(const KacwView& k);                         // KACW: the text heard as Morse, as Ear and from Machine
void drawHfReceived(const KaalHfView& h);                         // KAAL-HF: messages, the file, what is still arriving (nothing when nothing came)
bool saveReceivedFile(const KaalmFile& f, std::string& path);      // into the downloads folder of the settings folder; path: where it is
std::string myListenPosition();                                   // "latitude, longitude" of the listener, "" when not given
void setMyListenPosition(const std::string& p);
void drawStationTab(const AutoView& v);                           // about, schedule, links, weather, transmitter, songs played

}  // namespace kaalapp
