// Copyright (c) 2026 Kristijonas Adomaitis (adswill). All rights reserved.
// Use is governed by the KAVL Source Licence (LICENSE).

// KAVL engine: where the receiver's IQ comes from. KAAL's KavlRx feeds the engine through a source of its own (kaalapp/kavl_rx.cpp).
#pragma once
#include "kavl/kavl_common.h"

#include <functional>
#include <string>

class IqSource {
public:
    using Sink = std::function<void(const kavl::cf*, size_t)>;
    virtual ~IqSource() = default;
    virtual bool start(Sink sink) = 0;   // false: see error()
    virtual void stop() = 0;
    virtual double sampleRate() const = 0;
    virtual double offsetHz() const { return 0.0; }
    virtual std::string error() const { return err_; }
    // set by the receive engine before start(): seconds of samples it still has to work through. A source that can wait holds back while it is long.
    std::function<double()> backlogSec;
    virtual std::string name() const = 0;
protected:
    std::string err_;
};
