// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: KA Link (third_party/kalink, docs in ~/ka-link EXTERNAL-MODES.md). The app runs a KA Link server so OnAir can receive and transmit every kind of
// signal of this app without knowing them: the modes are made from one table (linkKinds()), so a new kind appears in OnAir by itself.
#pragma once
#include "kaalm_tx.h"
#include "dect2/source/source.h"
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace kaalapp {

// One kind of signal the app sends and receives. Every TxKind has exactly one entry (test kaalapp_link_ka checks it).
struct LinkKind {
    TxKind tx;
    int rxMode;            // AutoReceiver::setMode number
    const char* id;        // the mode id OnAir sees
    const char* name;
    const char* help;
};
const std::vector<LinkKind>& linkKinds();
double linkKindWidthHz(TxKind k);   // the occupied width of the kind, as the Broadcast page's link rate is worked out (kaalm_tx_ui.cpp linkWidthFor)
double linkKindRateHz(TxKind k);    // the SimTX rate the kind needs: what 'SimTX sample rate for this signal' says

// What starts a transmission for a kind: the app's own transmitter with the user's station settings, its IQ going to the sink instead of SimTX. Returns false
// with plain words in err. The window side wires it up (linkTxStarterFor); tests give their own.
using LinkTxStarter = std::function<bool(TxKind kind, double rateHz, std::function<std::unique_ptr<dect2::TxSink>()> sink, std::string& err)>;
using LinkTxStopper = std::function<void()>;

struct KaLink;
// Starts the server (writes the manifest); nullptr and err when it cannot. manifestDir empty: the system's folder.
std::shared_ptr<KaLink> startKaLink(LinkTxStarter start, LinkTxStopper stop, const std::string& manifestDir, std::string& err);
int kaLinkPort(const KaLink&);
void stopKaLink(std::shared_ptr<KaLink>& k);

}  // namespace kaalapp
