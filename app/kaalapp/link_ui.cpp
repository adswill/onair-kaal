// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// onair-kaal: the window's side of KA Link (kaal_link.h): the server runs while "Let OnAir use this app's modes" is on, and what OnAir asks of the
// transmitter (Panel is window-thread only) is done here, in remoteTick, for the link's threads that wait for it.
#include "kaal_link.h"
#include "app_log.h"
#include "api_run.h"
#include "api_settings.h"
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
        gLink = startKaLink(bridgeStarter(), bridgeStopper(), dir ? dir : "", err, bridgeSetter(), kaLinkFallback());
        if (!gLink) logLine("KA Link did not start: " + err);
        gWidth = -1;
    } else if (!s.settings.kaLink && gLink) {
        linkShutdown();
        gTried = false;
    }
    if (gLink) {   // the KAAL-M width is the one of the user's chosen signal: OnAir gets a new list when it changes
        const double w = signalNow(panel(s).set).widthHz();
        static int kp = -1;
        if (kp != panel(s).set.kavlProfile) { kp = panel(s).set.kavlProfile; setLinkKavlProfile(kp); if (gWidth == w) kaLinkRefreshModes(*gLink); }
        static int kaw = 0;
        if (kaw != panel(s).set.kaanAmWidth) { kaw = panel(s).set.kaanAmWidth; setLinkKaanAmWidth(kaw); if (gWidth == w) kaLinkRefreshModes(*gLink); }
        if (w != gWidth) { gWidth = w; setLinkKaalmWidth(w); kaLinkRefreshModes(*gLink); }
    }
}

void linkShutdown() {
    linkBridge().shutdown();   // a connection thread that waits for the window ends now
    stopKaLink(gLink);          // removes the manifest
}

// OnAir changed a setting: the same road as the API's /api/set (checked, all or nothing). While the link's own broadcast is on, what would start it again
// is refused: the new start would send to SimTX, not to OnAir.
static void linkSet(AppState& s, Panel& P, const std::shared_ptr<LinkWork>& w) {
    const ApiScope scope = w->app ? ApiScope::App : ApiScope::Station;
    const ApiSetting* t = apiSetting(scope, w->key);
    if (!t) { linkBridge().finish(w, false, "There is no setting " + w->key + "."); return; }
    if (!w->app && t->restarts && P.linkKindWas >= 0) { linkBridge().finish(w, false, "Stop the signal to change " + w->key + "."); return; }
    std::string value, err;
    if (!apiValue(*t, w->value, value, err)) { linkBridge().finish(w, false, err); return; }
    RemoteRequest q;
    q.command = w->app ? "app/set" : "set";
    RemoteCommand c;
    c.action = w->app ? "appset" : "set";
    c.key = w->key; c.value = value;
    q.commands.push_back(c);
    const ApiOutcome r = apiRunRequest(s, q);
    linkBridge().finish(w, r.error.empty(), r.error);
}

void linkTick(AppState& s) {
    std::vector<std::shared_ptr<LinkWork>> work;
    linkBridge().take(work);
    if (work.empty()) return;
    Panel& P = panel(s);
    for (const auto& w : work) {
        if (w->set) { linkSet(s, P, w); continue; }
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
