// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal remote control: a small web page and the API (docs/API.md), protected by a password. The server's threads never touch the program's state:
// the window thread publishes a snapshot, takes the requests, carries them out and gives each one its answer, which says what really happened.
#pragma once
#include <cstdint>
#include <functional>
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
    std::string more;                 // further fields, as JSON: ",\"name\":value" each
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
    std::string more;                                              // further fields, as JSON: ",\"name\":value" each
};
// One thing to do. action: see parseApiRequest. "set" "service" "live" "listenset" "appset" take key and value, "read" answers what key names.
struct RemoteCommand {
    std::string action, key, value;
    int station = 0, song = -1;
    int duration = 0, elapsed = 0;        // nowplaying: seconds (0 unknown)
    std::vector<std::string> next;        // nowplaying: upcoming titles, in play order
    bool cut = false;                     // the text was longer than it may be: value is its beginning
    int to = -1;                          // the place a song or picture goes to, from 0; picadd and picowner: who it is for, 0 the whole station
};
// What one call of the API asks for: all of it is done, or nothing.
struct RemoteRequest {
    uint64_t id = 0;
    std::string command;                  // as in the address, "listen/set"
    std::vector<RemoteCommand> commands;
    double waitSec = -1;                  // wait=: how long the answer may wait for a start or stop to be through; -1 not said
};
struct RemoteAnswer {
    int status = 200;
    std::string body = "{\"ok\":true}", type = "application/json";
    std::string plain = "ok";             // the same for /api/do, which answers in plain text
};

std::string jsonQuote(const std::string& s);   // "text" with the quotes; bytes that are no UTF-8 become U+FFFD
// {"ok":false,"error":"...","code":"not_possible"}
RemoteAnswer remoteError(int status, const std::string& code, const std::string& error);
std::string remoteStateJson(const RemoteState& s);
// The simple form of the API: /api/<command>?name=value. Gives the commands it means, or false and a sentence saying what was wrong.
bool parseApiRequest(const std::string& command, const std::string& params, std::vector<RemoteCommand>& out, std::string& error);
bool apiWait(const std::string& params, double& seconds, std::string& error);   // wait=0 .. 60; not there: -1
bool jsonToForm(const std::string& json, std::string& form, std::string& error);   // {"service":2,"next":["a","b"]} -> service=2&next=a&next=b
std::string apiHelp();   // every command with an example
bool parseRemoteCommand(const std::string& form, RemoteCommand& out, std::string* error = nullptr);   // "action=name&station=0&value=My+station"
std::string newRemotePassword();
std::string localAddress();   // this computer's address on the network, "127.0.0.1" when unknown
// the name an uploaded file is saved under: no folders, no leading dot, only songs, pictures, lyrics and documents; "" when it is refused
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
    std::vector<RemoteRequest> takeRequests();          // each one wants an answer()
    void answer(uint64_t id, const RemoteAnswer& a);   // its caller is waiting for it
    void setWake(std::function<void()> fn);            // called (from any thread) when a request arrives, so a sleeping window looks at once; before start()
    void setPickUpSeconds(int s);   // how long a request may wait for the window to take it before the caller hears 504 (10; for tests)
    uint64_t uploads() const;   // files received so far: the folder listing is read again when it moves
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace kaalapp
