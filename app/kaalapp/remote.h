// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal remote control: a small web page, protected by a password, to change station names and songs and to start or stop the broadcast
// from another device. The server thread never touches the program's state: the window thread publishes a snapshot and takes the commands.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace kaalapp {

struct RemoteStation {
    std::string name, callsign;
    bool mono = false, follow = false, shuffle = false;
    int repeat = 0;                   // 0 the list, 1 one song, 2 once (RepeatMode)
    std::string source = "songs";     // songs, web or data
    std::string url;                  // the web stream address
    int dataPort = 0;                 // where a data service takes its bytes
    std::string status;               // the web stream's or data stream's state while on air
    std::vector<std::string> songs;   // titles
    int playing = -1;                 // the song being sent now
    std::string next;                 // "Next: ..., in 12 s" while on air
};
struct RemoteState {
    bool onAir = false;
    std::string message;                    // why Start did not work, or ""
    std::vector<RemoteStation> stations;
    std::vector<std::string> folder;        // song file names that can be added (the folder chosen in Settings)
    std::vector<std::string> images;        // picture file names in that folder
    std::vector<std::string> pictures;      // the pictures being sent
    std::vector<std::pair<int, std::string>> rates;                // profile id, its line in the rate list
    std::vector<std::pair<int, std::string>> protections;          // protection number, its line in the Signal menu
    std::vector<std::pair<std::string, std::string>> values;       // every setting of the broadcast: key, value (the keys "set" takes)
};
// action: start stop next previous name callsign mono follow shuffle repeat add remove up down set picadd picremove nowplaying web clear restart dataport datamode senddata (docs/API.md)
struct RemoteCommand {
    std::string action, key, value;
    int station = 0, song = -1;
    int duration = 0, elapsed = 0;        // nowplaying: seconds (0 unknown)
    std::vector<std::string> next;        // nowplaying: upcoming titles, in play order
};

std::string remoteStateJson(const RemoteState& s);
// The simple form of the API: /api/<command>?name=value. Gives the commands it means, or false and a sentence saying what was wrong.
bool parseApiRequest(const std::string& command, const std::string& params, std::vector<RemoteCommand>& out, std::string& error);
std::string apiHelp();   // every command with an example
bool parseRemoteCommand(const std::string& form, RemoteCommand& out);   // "action=name&station=0&value=My+station"
std::string newRemotePassword();
std::string localAddress();   // this computer's address on the network, "127.0.0.1" when unknown
// the name an uploaded file is saved under: no folders, no leading dot, only songs and pictures; "" when it is refused
std::string safeUploadName(const std::string& name);

class RemoteServer {
public:
    RemoteServer();
    ~RemoteServer();
    bool start(int port, const std::string& password, std::string& err);   // port 0: any free one
    void stop();
    bool running() const;
    int port() const;
    void publish(const RemoteState& s);
    void setFolder(const std::string& dir);   // where uploads go ("": uploads are refused)
    std::vector<RemoteCommand> takeCommands();
    uint64_t uploads() const;   // files received so far: the folder listing is read again when it moves
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace kaalapp
