// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The KA Link hub: watches the manifest folder, owns one Link per running mode app, drops links that end.
#include "dect2/kalink/kalink.h"
#include <chrono>
#include <set>

namespace dect2::kalink {

Hub::Hub(HubOptions o) : opt_(std::move(o)) {
    if (opt_.dir.empty()) opt_.dir = defaultManifestDir();
}

Hub::~Hub() { stop(); }

void Hub::start() {
    if (th_.joinable()) return;
    stop_ = false;
    th_ = std::thread([this] { loop(); });
}

void Hub::stop() {
    {
        std::lock_guard<std::mutex> lk(cvMu_);
        stop_ = true;
    }
    cv_.notify_all();
    if (th_.joinable()) th_.join();
    std::map<std::string, Entry> gone;
    {
        std::lock_guard<std::mutex> lk(mu_);
        gone.swap(entries_);
    }
    for (auto& e : gone) e.second.link->close();
}

void Hub::loop() {
    while (!stop_) {
        scan();
        std::unique_lock<std::mutex> lk(cvMu_);
        cv_.wait_for(lk, std::chrono::milliseconds(opt_.rescanMs), [this] { return stop_.load(); });
    }
}

void Hub::rescanNow() { scan(); }

void Hub::scan() {
    std::lock_guard<std::mutex> sl(scanMu_);
    std::vector<Manifest> found = scanManifests(opt_.dir);
    if (found.empty() && opt_.fallback) {
        Manifest m;   // the no-token fallback, only when the user turned it on
        m.appId = "port7373";
        m.app = "port7373";
        m.name = "KA Link (port 7373)";
        m.port = kFallbackPort;
        found.push_back(m);
    }
    std::set<std::string> seen;
    std::vector<std::shared_ptr<Link>> toClose;
    for (const Manifest& m : found) {
        seen.insert(m.appId);
        std::lock_guard<std::mutex> lk(mu_);
        auto it = entries_.find(m.appId);
        if (it != entries_.end()) {
            Link& l = *it->second.link;
            if (!l.finished()) continue;
            // a refused link is not retried until the manifest changes (new token, port or pid); a plain disconnect is retried at the next scan
            if (l.snapshot().state == LinkState::Refused && it->second.man == m) continue;
            toClose.push_back(it->second.link);
            entries_.erase(it);
        }
        auto link = std::make_shared<Link>(m, opt_.link);
        if (created_) created_(*link);
        link->start();
        entries_[m.appId] = Entry{m, link};
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (auto it = entries_.begin(); it != entries_.end();) {
            if (!seen.count(it->first)) { toClose.push_back(it->second.link); it = entries_.erase(it); }
            else ++it;
        }
    }
    for (auto& l : toClose) l->close();   // outside the lock: close joins the I/O thread
}

std::vector<AppSnapshot> Hub::apps() const {
    std::vector<AppSnapshot> out;
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& e : entries_) {
        AppSnapshot s = e.second.link->snapshot();
        if (s.state == LinkState::Ready) out.push_back(std::move(s));
    }
    return out;
}

std::shared_ptr<Link> Hub::link(const std::string& appId) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = entries_.find(appId);
    return it == entries_.end() ? nullptr : it->second.link;
}

}  // namespace dect2::kalink
