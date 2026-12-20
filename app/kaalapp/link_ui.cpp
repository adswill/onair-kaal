// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: the window's side of KA Link (kaal_link.h): the server runs while "Let OnAir use this app's modes" is on, and what OnAir asks of the
// transmitter (Panel is window-thread only) is done here, in remoteTick, for the link's threads that wait for it.
#include "kaal_link.h"
#include "app_log.h"
#include "kaalm_tx_panel.h"
#include "remote_ui.h"
#include <cstdlib>

namespace kaalapp {

namespace {
std::shared_ptr<KaLink> gLink;
bool gTried = false;
double gWidth = -1;
}  // namespace

void linkSync(AppState& s) {
    if (s.settings.kaLink && !gLink && !gTried) {
        gTried = true;
        linkBridge().wake([] { remoteWakeNow(); });
        const char* dir = getenv("ONAIR_KAAL_LINK_DIR");   // developer and tests: another manifest folder
        std::string err;
        gLink = startKaLink(bridgeStarter(), bridgeStopper(), dir ? dir : "", err);
        if (!gLink) logLine("KA Link did not start: " + err);
        gWidth = -1;
    } else if (!s.settings.kaLink && gLink) {
        linkShutdown();
        gTried = false;
    }
    if (gLink) {   // the KAAL-M width is the one of the user's chosen signal: OnAir gets a new list when it changes
        const double w = signalNow(panel(s).set).widthHz();
        if (w != gWidth) { gWidth = w; setLinkKaalmWidth(w); kaLinkRefreshModes(*gLink); }
    }
}

void linkShutdown() {
    linkBridge().shutdown();   // a connection thread that waits for the window ends now
    stopKaLink(gLink);          // removes the manifest
}

void linkTick(AppState& s) {
    std::vector<std::shared_ptr<LinkWork>> work;
    linkBridge().take(work);
    if (work.empty()) return;
    Panel& P = panel(s);
    for (const auto& w : work) {
        if (!w->start) {
            if (P.linkKindWas >= 0) { P.ctl.stopAsync(); P.set.kind = P.linkKindWas; P.linkKindWas = -1; }
            linkBridge().finish(w, true, "");
            continue;
        }
        if (P.ctl.running()) { linkBridge().finish(w, false, "The app is already broadcasting."); continue; }
        const int was = P.set.kind;
        P.set.kind = (int)w->kind;
        P.sinkOverride = w->sink;
        P.sinkRate = w->rate;
        startMusic(s, P);
        P.sinkOverride = nullptr;
        if (P.msg.empty() && P.ctl.running()) { P.linkKindWas = was; linkBridge().finish(w, true, ""); }
        else { P.set.kind = was; linkBridge().finish(w, false, P.msg.empty() ? "The broadcast did not start." : P.msg); }
    }
}

}  // namespace kaalapp
