// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// The network ends of a data service. Sending: whatever arrives on a port, as UDP datagrams or over a TCP connection, goes on air.
// Receiving: what comes off the air is sent as UDP datagrams to the same computer, and to every program connected to that port over TCP.
// Both ends only talk to programs on this computer (127.0.0.1), so nothing is opened to the network.
#pragma once
#include <cstdint>
#include "dect2/kaalm/data_stream.h"
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace kaalapp {

class DataInput {
public:
    DataInput();
    ~DataInput();
    // Listens on 127.0.0.1:port for UDP and TCP. Port 0: any free one (tests).
    bool start(int port, std::string& err);
    void stop();
    int port() const;
    std::shared_ptr<dect2::kaalm::DataPacker> packer() const;
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

class DataOutput {
public:
    DataOutput();
    ~DataOutput();
    bool start(int port, std::string& err);   // serves TCP on the port and sends UDP to it
    void stop();
    int port() const;
    void send(const uint8_t* d, size_t n);    // from any thread
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

// The receiver's side of all data services: service 1 comes out on port kDataOutPort, service 2 on the next, and so on. A port is opened when
// the first data of that service arrives.
constexpr int kDataInPort = 5000, kDataOutPort = 5100;
class DataOutputs {
public:
    void deliver(int service, const std::vector<uint8_t>& d);   // from any thread
    // One line per service that has delivered something: "Data from service 2: 14 KB, on port 5101 (UDP and TCP)"
    std::vector<std::string> lines() const;
    void clear();
private:
    struct One { std::unique_ptr<DataOutput> out; uint64_t bytes = 0; std::string err; };
    mutable std::mutex mu_;
    One one_[8];
};

}  // namespace kaalapp
