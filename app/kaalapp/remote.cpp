// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "remote.h"
#include "net/netcompat.h"
#include "dect2/common/u8file.h"
#include <filesystem>
#include <fstream>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>
#include <thread>

namespace kaalapp {
namespace {

const char* kPage = R"PAGE(<!doctype html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>OnAir KAAL remote</title><style>
body{font:16px system-ui,sans-serif;background:#0d1117;color:#e6edf3;margin:0 auto;max-width:640px;padding:16px}
input,button,select{font:inherit;background:#161b22;color:#e6edf3;border:1px solid #30363d;border-radius:6px;padding:8px}
button{cursor:pointer}button.go{background:#238636}button.stop{background:#b62324}
fieldset{border:1px solid #30363d;border-radius:8px;margin:14px 0}li{margin:6px 0}li button{padding:2px 8px;margin-left:4px}
.now{color:#3fb950}.warn{color:#ff8c66}table{width:100%}td{padding:3px 0}</style></head><body><h2>OnAir KAAL remote</h2>
<div id="login"><input id="pw" type="password" placeholder="Password"> <button onclick="login()">Connect</button></div>
<div id="msg" class="warn"></div><div id="app"></div><script>
let key=localStorage.getItem('kaalkey')||'',last='';
const $=i=>document.getElementById(i);
function el(t,text,fn){const e=document.createElement(t);if(text!==undefined)e.textContent=text;if(fn)e.onclick=fn;return e}
function login(){key=$('pw').value.trim();localStorage.setItem('kaalkey',key);last='';load()}
async function send(action,station,value,song){
 await fetch('/api/do',{method:'POST',headers:{'X-Key':key},body:new URLSearchParams({action,station:station||0,value:value||'',song:song===undefined?-1:song})});
 setTimeout(()=>{last='';load(true)},400)}
function field(label,val,i,action){const l=el('label',label+' '),n=el('input');n.value=val;n.onchange=()=>{n.blur();send(action,i,n.value)};l.appendChild(n);return l}
function tick(label,on,fn){const m=el('label'),c=el('input');c.type='checkbox';c.checked=on;c.onchange=()=>{c.blur();fn(c.checked?'1':'0')};m.appendChild(c);m.appendChild(document.createTextNode(' '+label+' '));return m}
function pick(list,val,fn){const s=el('select');list.forEach(([v,t])=>{const o=el('option',t);o.value=v;s.appendChild(o)});s.value=val;s.onchange=()=>{s.blur();fn(s.value)};return s}
function set(key,value){fetch('/api/do',{method:'POST',headers:{'X-Key':key_()},body:new URLSearchParams({action:'set',key,value})}).then(()=>setTimeout(()=>{last='';load(true)},400))}
function key_(){return key}
function row(t,label,node){const r=t.insertRow();r.insertCell().textContent=label;r.insertCell().appendChild(node)}
function text(k,v){const n=el('input');n.value=v;n.onchange=()=>{n.blur();set(k,n.value)};return n}
function settings(a,s){const v=s.values,f=el('fieldset');f.appendChild(el('legend','Broadcast'));const t=el('table');f.appendChild(t);
 row(t,'Services',pick([1,2,3,4,5,6,7,8].map(n=>[n,n]),v.stations,x=>set('stations',x)));
 row(t,'Signal',pick([['1','Strong (narrower)'],['0','Weak OK (wider)']],v.strong,x=>set('strong',x)));
 row(t,'Bitrate',pick(s.rates,v.profile,x=>set('profile',x)));
 row(t,'Level (0.05 to 1)',text('level',v.level));
 row(t,'',tick('Send the song guide',v.guide==='1',x=>set('guide',x)));
 f.appendChild(el('small','Changing these while on air restarts the broadcast.'));a.appendChild(f);
 const g=el('fieldset');g.appendChild(el('legend','Station information'));const u=el('table');g.appendChild(u);
 row(u,'Station name',text('stationname',v.stationname));
 [['website','Website'],['email','Email'],['social','Social media'],['weather','Weather'],['position','Position (lat, lon)']].forEach(([k,n])=>row(u,n,text(k,v[k])));
 row(u,'',tick('Song titles as now-playing text',v.titles==='1',x=>set('titles',x)));
 row(u,'Now playing',text('nowplaying',v.nowplaying));row(u,'Country (2 letters)',text('country',v.country));row(u,'Language (2 letters)',text('language',v.language));row(u,'About',text('bio',v.bio));a.appendChild(g);
 const l=el('fieldset');l.appendChild(el('legend','SimTX link'));const w=el('table');l.appendChild(w);
 row(w,'Address',text('host',v.host));row(w,'Port',text('port',v.port));row(w,'',tick('Link rate follows the signal',v.match==='1',x=>set('match',x)));row(w,'Link rate (Hz)',text('linkrate',v.linkrate));a.appendChild(l);
 const p=el('fieldset');p.appendChild(el('legend','Pictures'));const o=el('ol');s.pictures.forEach((n,k)=>{const li=el('li',n);li.appendChild(el('button','Remove',()=>send('picremove',0,'',k)));o.appendChild(li)});p.appendChild(o);
 if(s.images.length)p.appendChild(pick([['','Add a picture...']].concat(s.images.map(n=>[n,n])),'',x=>send('picadd',0,x)));a.appendChild(p)}
async function upload(files){for(const f of files){$('msg').textContent='Uploading '+f.name+'...';
 const r=await fetch('/api/upload?name='+encodeURIComponent(f.name),{method:'POST',headers:{'X-Key':key},body:f});if(!r.ok){alert(f.name+': '+await r.text())}}last='';load(true)}
function draw(s){const a=$('app');a.textContent='';
 a.appendChild(el('p',s.onAir?'On air':'Stopped'));
 const b=el('button',s.onAir?'Stop broadcasting':'Start broadcasting',()=>send(s.onAir?'stop':'start'));b.className=s.onAir?'stop':'go';a.appendChild(b);
 s.stations.forEach((st,i)=>{const f=el('fieldset');f.appendChild(el('legend','Service '+(i+1)));
  f.appendChild(field('Name',st.name,i,'name'));f.appendChild(el('br'));f.appendChild(field('Callsign',st.callsign,i,'callsign'));f.appendChild(el('br'));
  f.appendChild(tick('Mono',st.mono,x=>send('mono',i,x)));f.appendChild(tick('Name follows the song',st.follow,x=>send('follow',i,x)));f.appendChild(tick('Shuffle',st.shuffle,x=>send('shuffle',i,x)));
  f.appendChild(pick([['0','Repeat the list'],['1','Repeat one song'],['2','Play once']],st.repeat,x=>send('repeat',i,x)));
  const o=el('ol');st.songs.forEach((t,k)=>{const li=el('li',t);if(k===st.playing)li.className='now';
   li.appendChild(el('button','↑',()=>send('up',i,'',k)));li.appendChild(el('button','↓',()=>send('down',i,'',k)));li.appendChild(el('button','Remove',()=>send('remove',i,'',k)));o.appendChild(li)});f.appendChild(o);
  if(s.onAir){f.appendChild(el('button','Previous song',()=>send('previous',i)));f.appendChild(el('button','Next song',()=>send('next',i)))}
  if(s.folder.length){const sel=el('select');sel.appendChild(el('option','Add a song...'));s.folder.forEach(n=>sel.appendChild(el('option',n)));
   sel.onchange=()=>{const v=sel.value;sel.blur();send('add',i,v)};f.appendChild(el('br'));f.appendChild(sel)}
  a.appendChild(f)});
 settings(a,s);
 const up=el('input');up.type='file';up.multiple=true;up.accept='audio/*,image/*';up.onchange=()=>{upload(up.files);up.blur()};
 const box=el('fieldset');box.appendChild(el('legend','Upload songs or pictures'));box.appendChild(up);a.appendChild(box)}
async function load(force){if(!key)return;try{
 const r=await fetch('/api/state',{headers:{'X-Key':key}});
 if(r.status===401){$('msg').textContent='Wrong password.';$('login').style.display='';key='';return}
 const t=await r.text(),s=JSON.parse(t);$('login').style.display='none';$('msg').textContent=s.message;
 const busy=document.activeElement&&['INPUT','SELECT'].includes(document.activeElement.tagName);
 if(t!==last&&(force||!busy)){last=t;draw(s)}}catch(e){$('msg').textContent='Cannot reach the broadcaster.'}}
load();setInterval(load,2000);
</script></body></html>)PAGE";

std::string quote(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
        else if (c < 32) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += (char)c;
    }
    return o + "\"";
}

std::string urlDecode(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '+') o += ' ';
        else if (s[i] == '%' && i + 2 < s.size() && std::isxdigit((unsigned char)s[i + 1]) && std::isxdigit((unsigned char)s[i + 2])) {
            o += (char)std::strtol(s.substr(i + 1, 2).c_str(), nullptr, 16);
            i += 2;
        } else o += s[i];
    }
    return o;
}

// the value of a header, case of the name ignored
std::string header(const std::string& head, const char* name) {
    const size_t n = std::strlen(name);
    for (size_t at = head.find("\r\n"); at != std::string::npos; at = head.find("\r\n", at + 2)) {
        const size_t b = at + 2;
        if (b + n >= head.size() || head[b + n] != ':') continue;
        bool same = true;
        for (size_t i = 0; i < n; i++) same = same && std::tolower((unsigned char)head[b + i]) == std::tolower((unsigned char)name[i]);
        if (!same) continue;
        size_t v = b + n + 1, e = head.find("\r\n", v);
        while (v < head.size() && head[v] == ' ') v++;
        return head.substr(v, e == std::string::npos ? e : e - v);
    }
    return "";
}

}  // namespace

std::string remoteStateJson(const RemoteState& s) {
    std::string o = "{\"onAir\":" + std::string(s.onAir ? "true" : "false") + ",\"message\":" + quote(s.message) + ",\"stations\":[";
    for (size_t i = 0; i < s.stations.size(); i++) {
        const RemoteStation& t = s.stations[i];
        o += (i ? "," : "") + std::string("{\"name\":") + quote(t.name) + ",\"callsign\":" + quote(t.callsign) + ",\"mono\":" + (t.mono ? "true" : "false") +
             ",\"follow\":" + (t.follow ? "true" : "false") + ",\"shuffle\":" + (t.shuffle ? "true" : "false") + ",\"repeat\":" + std::to_string(t.repeat) +
             ",\"playing\":" + std::to_string(t.playing) + ",\"songs\":[";
        for (size_t k = 0; k < t.songs.size(); k++) o += (k ? "," : "") + quote(t.songs[k]);
        o += "]}";
    }
    auto list = [&](const char* name, const std::vector<std::string>& v) {
        o += std::string(",\"") + name + "\":[";
        for (size_t k = 0; k < v.size(); k++) o += (k ? "," : "") + quote(v[k]);
        o += "]";
    };
    o += "]";
    list("folder", s.folder);
    list("images", s.images);
    list("pictures", s.pictures);
    o += ",\"rates\":[";
    for (size_t k = 0; k < s.rates.size(); k++) o += (k ? "," : "") + std::string("[") + std::to_string(s.rates[k].first) + "," + quote(s.rates[k].second) + "]";
    o += "],\"values\":{";
    for (size_t k = 0; k < s.values.size(); k++) o += (k ? "," : "") + quote(s.values[k].first) + ":" + quote(s.values[k].second);
    return o + "}}";
}

bool parseRemoteCommand(const std::string& form, RemoteCommand& out) {
    out = RemoteCommand();
    for (size_t at = 0; at < form.size();) {
        size_t amp = form.find('&', at);
        if (amp == std::string::npos) amp = form.size();
        const std::string pair = form.substr(at, amp - at);
        at = amp + 1;
        const size_t eq = pair.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = pair.substr(0, eq), v = urlDecode(pair.substr(eq + 1));
        if (k == "action") out.action = v;
        else if (k == "value") out.value = v;
        else if (k == "key") out.key = v;
        else if (k == "station") out.station = std::atoi(v.c_str());
        else if (k == "song") out.song = std::atoi(v.c_str());
        else if (k == "title") out.value = v;
        else if (k == "duration") out.duration = std::max(0, std::min(65535, std::atoi(v.c_str())));
        else if (k == "elapsed") out.elapsed = std::max(0, std::min(65535, std::atoi(v.c_str())));
        else if (k == "next" && !v.empty() && out.next.size() < 8) out.next.push_back(v);
    }
    for (const char* a : {"start", "stop", "next", "previous", "name", "callsign", "mono", "follow", "shuffle", "repeat", "add", "remove", "up", "down", "set", "picadd", "picremove", "nowplaying"})
        if (out.action == a) return true;
    return false;
}

std::string safeUploadName(const std::string& name) {
    const size_t cut = name.find_last_of("/\\");
    std::string n = cut == std::string::npos ? name : name.substr(cut + 1);
    std::string o;
    for (char ch : n) if ((unsigned char)ch >= 32 && !std::strchr(":*?\"<>|", ch)) o += ch;
    while (!o.empty() && (o[0] == '.' || o[0] == ' ')) o.erase(0, 1);
    const size_t dot = o.rfind('.');
    if (dot == std::string::npos || dot == 0 || o.size() > 180) return "";
    std::string e = o.substr(dot + 1);
    for (char& ch : e) ch = (char)std::tolower((unsigned char)ch);
    for (const char* ok : {"wav", "flac", "mp3", "ogg", "oga", "opus", "mka", "aiff", "aif", "jpg", "jpeg", "png", "bmp", "gif"})
        if (e == ok) return o;
    return "";
}

std::string newRemotePassword() {
    static const char set[] = "abcdefghjkmnpqrstuvwxyz23456789";   // no look-alikes
    std::random_device rd;
    std::string o;
    for (int i = 0; i < 10; i++) o += set[rd() % (sizeof set - 1)];
    return o;
}

std::string localAddress() {
    dect2::netInit();
    std::string out = "127.0.0.1";
    const dect2::sock_t s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s == dect2::kBadSock) return out;
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(9);
    inet_pton(AF_INET, "192.0.2.1", &to.sin_addr);   // a UDP "connect" sends nothing; it only picks the network card
    sockaddr_in me{};
    socklen_t n = sizeof me;
    char b[64];
    if (::connect(s, (const sockaddr*)&to, sizeof to) == 0 && getsockname(s, (sockaddr*)&me, &n) == 0 && inet_ntop(AF_INET, &me.sin_addr, b, sizeof b)) out = b;
    dect2::sockClose(s);
    return out;
}

struct RemoteServer::Impl {
    dect2::sock_t listener = dect2::kBadSock;
    std::thread th;
    std::atomic<bool> quit{false};
    int port = 0;
    std::string password;
    std::mutex mu;
    std::string folder;   // guarded by mu
    std::string state = remoteStateJson(RemoteState());
    std::vector<RemoteCommand> commands;

    void reply(dect2::sock_t c, const char* status, const char* type, const std::string& body) {
        const std::string all = std::string("HTTP/1.1 ") + status + "\r\nContent-Type: " + type + "\r\nContent-Length: " + std::to_string(body.size()) +
                                "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n" + body;
        for (size_t sent = 0; sent < all.size();) {
            if (dect2::sockWait(c, true, 2000) <= 0) return;
            const long long k = dect2::sockSend(c, all.data() + sent, all.size() - sent);
            if (k <= 0) return;
            sent += (size_t)k;
        }
    }

    // the rest of an upload goes straight to a file in the chosen folder
    void upload(dect2::sock_t c, const std::string& target, std::string have, unsigned long long length) {
        const size_t q = target.find("name=");
        const std::string name = q == std::string::npos ? "" : safeUploadName(urlDecode(target.substr(q + 5)));
        std::string dir;
        { std::lock_guard<std::mutex> l(mu); dir = folder; }
        if (dir.empty()) return reply(c, "409 Conflict", "text/plain", "Choose a music folder in the program's Settings first.");
        if (name.empty()) return reply(c, "400 Bad Request", "text/plain", "Only songs and pictures can be uploaded.");
        if (length == 0 || length > (500ull << 20)) return reply(c, "413 Payload Too Large", "text/plain", "The file is empty or larger than 500 MB.");
        const std::filesystem::path base = dect2::u8file(dir);
        std::filesystem::path to = base / dect2::u8file(name);
        std::error_code ec;
        for (int i = 2; std::filesystem::exists(to, ec) && i < 1000; i++) {   // never overwrites
            const size_t dot = name.rfind('.');
            to = base / dect2::u8file(name.substr(0, dot) + " (" + std::to_string(i) + ")" + name.substr(dot));
        }
        std::filesystem::path part = to;
        part += ".part";
        bool ok = false;
        {
            std::ofstream f(part, std::ios::binary | std::ios::trunc);
            if (have.size() > length) have.resize((size_t)length);
            f.write(have.data(), (std::streamsize)have.size());
            unsigned long long got = have.size();
            std::vector<char> b(65536);
            auto idle = std::chrono::steady_clock::now();
            while (f && !quit && got < length && std::chrono::steady_clock::now() - idle < std::chrono::seconds(10)) {
                if (dect2::sockWait(c, false, 100) <= 0) continue;
                const long long k = dect2::sockRecv(c, b.data(), (size_t)std::min<unsigned long long>(b.size(), length - got));
                if (k <= 0) break;
                f.write(b.data(), (std::streamsize)k);
                got += (unsigned long long)k;
                idle = std::chrono::steady_clock::now();
            }
            f.close();
            ok = !f.fail() && got == length;
        }
        if (ok) std::filesystem::rename(part, to, ec);
        if (!ok || ec) {
            std::filesystem::remove(part, ec);
            return reply(c, "500 Internal Server Error", "text/plain", "The upload did not finish.");
        }
        reply(c, "200 OK", "text/plain", "ok");
    }

    void serve(dect2::sock_t c) {
        std::string req;
        size_t headEnd = std::string::npos, want = 0;
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!quit && std::chrono::steady_clock::now() < until && req.size() < 32768) {
            if (headEnd != std::string::npos && req.size() >= headEnd + 4 + want) break;
            if (dect2::sockWait(c, false, 100) <= 0) continue;
            char b[4096];
            const long long k = dect2::sockRecv(c, b, sizeof b);
            if (k <= 0) break;
            req.append(b, (size_t)k);
            if (headEnd == std::string::npos && (headEnd = req.find("\r\n\r\n")) != std::string::npos && req.rfind("POST /api/upload?", 0) == 0) {
                const std::string h = req.substr(0, headEnd);
                if (header(h, "X-Key") != password) { std::this_thread::sleep_for(std::chrono::milliseconds(500)); return reply(c, "401 Unauthorized", "text/plain", "wrong password"); }
                return upload(c, h.substr(0, h.find(" HTTP")), req.substr(headEnd + 4), std::strtoull(header(h, "Content-Length").c_str(), nullptr, 10));
            }
            if (headEnd != std::string::npos && !want)
                want = (size_t)std::min(16384, std::max(0, std::atoi(header(req.substr(0, headEnd), "Content-Length").c_str())));
        }
        if (headEnd == std::string::npos || req.size() < headEnd + 4 + want) return;
        const std::string head = req.substr(0, headEnd), body = req.substr(headEnd + 4, want);
        if (head.rfind("GET / ", 0) == 0) return reply(c, "200 OK", "text/html; charset=utf-8", kPage);
        const bool wantsState = head.rfind("GET /api/state ", 0) == 0, wantsDo = head.rfind("POST /api/do ", 0) == 0;
        if (!wantsState && !wantsDo) return reply(c, "404 Not Found", "text/plain", "not found");
        if (header(head, "X-Key") != password) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));   // slows down guessing
            return reply(c, "401 Unauthorized", "text/plain", "wrong password");
        }
        if (wantsState) {
            std::string s;
            { std::lock_guard<std::mutex> l(mu); s = state; }
            return reply(c, "200 OK", "application/json", s);
        }
        RemoteCommand cmd;
        if (!parseRemoteCommand(body, cmd)) return reply(c, "400 Bad Request", "text/plain", "unknown command");
        {
            std::lock_guard<std::mutex> l(mu);
            if (commands.size() < 100) commands.push_back(cmd);
        }
        reply(c, "200 OK", "text/plain", "ok");
    }

    void run() {
        while (!quit) {
            if (dect2::sockWait(listener, false, 200) <= 0) continue;
            const dect2::sock_t c = accept(listener, nullptr, nullptr);
            if (c == dect2::kBadSock) continue;
            serve(c);
            dect2::sockClose(c);
        }
    }
};

RemoteServer::RemoteServer() : p_(new Impl) {}
RemoteServer::~RemoteServer() { stop(); }

bool RemoteServer::start(int port, const std::string& password, std::string& err) {
    stop();
    if (password.empty()) { err = "No password."; return false; }
    dect2::netInit();
    const dect2::sock_t s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == dect2::kBadSock) { err = "No network."; return false; }
#ifndef _WIN32
    const int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof one);
#endif
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((uint16_t)port);
    socklen_t n = sizeof a;
    if (dect2::netgate::bind(s, (const sockaddr*)&a, sizeof a) != 0 || listen(s, 8) != 0 || getsockname(s, (sockaddr*)&a, &n) != 0) {
        dect2::sockClose(s);
        err = "Port " + std::to_string(port) + " is already used by another program.";
        return false;
    }
    p_->listener = s;
    p_->port = ntohs(a.sin_port);
    p_->password = password;
    p_->quit = false;
    p_->th = std::thread([this] { p_->run(); });
    return true;
}

void RemoteServer::stop() {
    p_->quit = true;
    if (p_->th.joinable()) p_->th.join();
    if (p_->listener != dect2::kBadSock) dect2::sockClose(p_->listener);
    p_->listener = dect2::kBadSock;
    p_->commands.clear();
}

bool RemoteServer::running() const { return p_->listener != dect2::kBadSock; }
int RemoteServer::port() const { return p_->port; }

void RemoteServer::setFolder(const std::string& dir) {
    std::lock_guard<std::mutex> l(p_->mu);
    p_->folder = dir;
}

void RemoteServer::publish(const RemoteState& s) {
    std::string j = remoteStateJson(s);
    std::lock_guard<std::mutex> l(p_->mu);
    p_->state = std::move(j);
}

std::vector<RemoteCommand> RemoteServer::takeCommands() {
    std::lock_guard<std::mutex> l(p_->mu);
    std::vector<RemoteCommand> o;
    o.swap(p_->commands);
    return o;
}

}  // namespace kaalapp
