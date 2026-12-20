// Copyright (c) 2026 Kristijonas Adomaitis (adswill). All rights reserved.
// Use is governed by the KAVL Source Licence (LICENSE).

// KAVL engine: where the transmitter's IQ goes (a sink). KAAL's KavlTx gives the engine one that collects the samples.
#pragma once
#include "kavl/kavl_common.h"

#include <atomic>
#include <string>

// Where the transmitter's IQ goes. The transmit engine calls open() on its own thread (a TCP port waits there for a connection), then write()
// for every piece, and close().
class IqSink {
public:
    virtual ~IqSink() = default;
    virtual bool open(const std::atomic<bool>& quit, std::string& err) = 0;
    virtual bool write(const kavl::cf* x, size_t n, bool mirror) = 0;   // false: the other end is gone
    virtual void close() = 0;
    virtual double rate() const = 0;
    virtual bool realtime() const = 0;   // the engine paces what it writes to real time (a sound card does it by itself)
    virtual bool once() const = 0;       // the programme is written once and ends (a file); else it repeats like a radio's
    virtual std::string describe() const = 0;
};
