// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

#include "remote.h"
#include <cctype>
#include <cmath>
#include <cstdlib>
#include "api_settings.h"
#include "now_playing.h"
#include "net/netcompat.h"
#include "dect2/common/u8file.h"
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <list>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <thread>

namespace kaalapp {

std::string jsonQuote(const std::string& s) {
    std::string o = "\"";
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') { o += '\\'; o += (char)c; i++; continue; }
        if (c == '\n') { o += "\\n"; i++; continue; }
        if (c < 32) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; i++; continue; }
        // a file name or a text off the air can hold anything: one bad byte made the whole answer unreadable for a strict reader
        const size_t n = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
        bool ok = n > 0 && i + n <= s.size();
        for (size_t k = 1; ok && k < n; k++) ok = ((unsigned char)s[i + k] & 0xC0) == 0x80;
        if (ok && n > 2) {   // overlong forms, surrogates and what lies beyond the last character
            const unsigned char d = (unsigned char)s[i + 1];
            ok = !(c == 0xE0 && d < 0xA0) && !(c == 0xED && d > 0x9F) && !(c == 0xF0 && d < 0x90) && !(c == 0xF4 && d > 0x8F);
        }
        if (ok) { o.append(s, i, n); i += n; } else { o += "\xEF\xBF\xBD"; i++; }
    }
    return o + "\"";
}

RemoteAnswer remoteError(int status, const std::string& code, const std::string& error) {
    RemoteAnswer a;
    a.status = status;
    a.body = "{\"ok\":false,\"error\":" + jsonQuote(error) + ",\"code\":" + jsonQuote(code) + "}";
    a.plain = error;
    return a;
}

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
let why='',whyAt=0;
async function post(o){const r=await fetch('/api/do',{method:'POST',headers:{'X-Key':key},body:new URLSearchParams(o)});why=r.ok?'':await r.text();whyAt=Date.now();last='';load(true)}
function send(action,station,value,song){return post({action,station:station||0,value:value||'',song:song===undefined?-1:song})}
function field(label,val,i,action){const l=el('label',label+' '),n=el('input');n.value=val;n.onchange=()=>{n.blur();send(action,i,n.value)};l.appendChild(n);return l}
function tick(label,on,fn){const m=el('label'),c=el('input');c.type='checkbox';c.checked=on;c.onchange=()=>{c.blur();fn(c.checked?'1':'0')};m.appendChild(c);m.appendChild(document.createTextNode(' '+label+' '));return m}
function pick(list,val,fn){const s=el('select');list.forEach(([v,t])=>{const o=el('option',t);o.value=v;s.appendChild(o)});s.value=val;s.onchange=()=>{s.blur();fn(s.value)};return s}
function set(key,value){post({action:'set',key,value})}
function row(t,label,node){const r=t.insertRow();r.insertCell().textContent=label;r.insertCell().appendChild(node)}
function text(k,v){const n=el('input');n.value=v;n.onchange=()=>{n.blur();set(k,n.value)};return n}
function settings(a,s){const v=s.values,f=el('fieldset');f.appendChild(el('legend','Broadcast'));const t=el('table');f.appendChild(t);
 row(t,'Services',pick([1,2,3,4,5,6,7,8].map(n=>[n,n]),v.stations,x=>set('stations',x)));
 row(t,'Signal',pick(s.protections,v.protection,x=>set('protection',x)));
 row(t,'Bitrate',pick(s.rates,v.profile,x=>set('profile',x)));
 row(t,'',tick('Works with KAAL 1.9 and older',v.oldsignal==='1',x=>set('oldsignal',x)));
 row(t,'Level (0.05 to 1)',text('level',v.level));
 row(t,'Waterfall text',text('imprint',v.imprint));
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
  if(s.onAir){f.appendChild(el('button','Previous song',()=>send('previous',i)));f.appendChild(el('button','Next song',()=>send('next',i)));const n=el('small',st.next);n.id='next'+i;f.appendChild(n)}
  if(s.folder.length){const sel=el('select');sel.appendChild(el('option','Add a song...'));s.folder.forEach(n=>sel.appendChild(el('option',n)));
   sel.onchange=()=>{const v=sel.value;sel.blur();send('add',i,v)};f.appendChild(el('br'));f.appendChild(sel)}
  a.appendChild(f)});
 settings(a,s);
 const up=el('input');up.type='file';up.multiple=true;up.accept='audio/*,image/*';up.onchange=()=>{upload(up.files);up.blur()};
 const box=el('fieldset');box.appendChild(el('legend','Upload songs or pictures'));box.appendChild(up);a.appendChild(box)}
async function load(force){if(!key)return;try{
 const r=await fetch('/api/state',{headers:{'X-Key':key}});
 if(r.status===401){$('msg').textContent='Wrong password.';$('login').style.display='';key='';return}
 const t=await r.text(),s=JSON.parse(t);$('login').style.display='none';$('msg').textContent=why&&Date.now()-whyAt<8000?why:s.message;
 const busy=document.activeElement&&['INPUT','SELECT'].includes(document.activeElement.tagName);
 const same=JSON.stringify(s,(k,v)=>k==='next'?'':v);
 if(same!==last&&(force||!busy)){last=same;draw(s)}
 s.stations.forEach((st,i)=>{const n=$('next'+i);if(n)n.textContent=st.next})}catch(e){$('msg').textContent='Cannot reach the broadcaster.'}}
load();setInterval(load,2000);
</script></body></html>)PAGE";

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

struct ApiDoc { const char* name; const char* use; const char* what; };
const ApiDoc kApi[] = {
    {"state", "/api/state", "Everything at a glance: on air or not, services, songs, settings, receiver"},
    {"settings", "/api/settings?service=1", "Every setting with its value, what it takes and what it does"},
    {"help", "/api/help", "This list"},
    {"start", "/api/start", "Start broadcasting; answers once the signal goes out, or why it does not (wait=SECONDS, 15 if left out)"},
    {"stop", "/api/stop", "Stop broadcasting"},
    {"restart", "/api/restart", "Stop and start again"},
    {"set", "/api/set?stationname=My+Radio&weather=Sunny", "Change settings of the whole station, several at once"},
    {"service", "/api/service?service=1&name=Rock&shuffle=on", "Change settings of one service, several at once"},
    {"songs", "/api/songs?service=1", "The song list with numbers, files and what plays"},
    {"next", "/api/next?service=1", "Skip to the next song"},
    {"previous", "/api/previous?service=1", "Go back a song"},
    {"play", "/api/play?service=1&song=3", "Go on with song number 3 (inSeconds in the answer: when it is heard)"},
    {"add", "/api/add?service=1&file=song.mp3", "Add a song from the music folder (file= may repeat; all=1: the whole folder; at=2: as number 2)"},
    {"remove", "/api/remove?service=1&song=3", "Remove song number 3"},
    {"move", "/api/move?service=1&song=3&to=1", "Move a song: to=up, to=down or a number"},
    {"clear", "/api/clear?service=1", "Empty the song list"},
    {"nowplaying", "/api/nowplaying?service=1&title=Artist+-+Song&duration=200&elapsed=0&next=Another+Song", "Show what is playing (next= may repeat, up to 8)"},
    {"web", "/api/web?service=1&url=http://example.com:8000/live", "Take a service's sound from a web stream (url= empty: back to songs)"},
    {"live", "/api/live?service=1&on=1&gain=3", "Take a service's sound from a live input, and set that input"},
    {"devices", "/api/devices", "The sound inputs of this computer"},
    {"data", "/api/data?service=2&on=1&port=5001", "Turn a service into a data stream, or back (on=0)"},
    {"send", "/api/send?service=2&text=hello", "Send text over a data service that is on air"},
    {"picture", "/api/picture?add=cover.jpg&for=1   ?picture=2&to=up   ?picture=2&logo=on   ?remove=1", "Add, order, assign or remove the pictures the station sends"},
    {"kams/send", "/api/kams/send?text=CQ+CQ&speed=balanced", "KAMS: send a text message (speed= must match the running speed; change it with /api/set?kamsprofile=)"},
    {"kams/messages", "/api/kams/messages", "KAMS: the messages the receiver has heard"},
    {"talk", "/api/talk?on=1&for=20", "Talk over the music: the microphone is heard until on=0, or for= seconds (needs microphone=on)"},
    {"widen", "/api/widen", "Pick the narrowest signal that holds the bit rates the services ask for"},
    {"testlink", "/api/testlink", "Check that SimTX can be reached"},
    {"spotify", "/api/spotify?connect=1", "Connect a Spotify account for song information, or disconnect it (connect=0)"},
    {"upload", "POST /api/upload?name=song.mp3", "Put a file into the music folder (add=1&service=1: and at the end of that list)"},
    {"listen", "/api/listen", "The receiver: connection, signal, station, song, services, text, pictures"},
    {"listen/start", "/api/listen/start?host=127.0.0.1&port=1234&frequency=144.8", "Connect the receiver; takes every setting of /api/listen/set"},
    {"listen/stop", "/api/listen/stop", "Disconnect the receiver"},
    {"listen/set", "/api/listen/set?frequency=144.8&volume=80", "Change settings of the receiver, several at once"},
    {"listen/step", "/api/listen/step?by=-1", "Tune by that many steps"},
    {"listen/skip", "/api/listen/skip", "Skip the song, on a service that lets you"},
    {"listen/live", "/api/listen/live", "Back to what is on air now"},
    {"listen/picture", "/api/listen/picture?number=1", "A received picture, as a JPEG"},
    {"listen/file", "/api/listen/file", "The received file (save=1: save it on this computer instead)"},
    {"rig", "/api/rig", "The radio: connection, frequency in MHz, mode, PTT, SWR, power, level, tuning"},
    {"rig/set", "/api/rig/set?frequency=14.2&mode=USB&rigkind=rigctld", "Tune the radio (frequency in MHz, mode) and change the rig settings, several at once"},
    {"rig/tune", "/api/rig/tune?on=1", "Send the tune tone for the antenna tuner (on=0 stops it); time, pitch and level are rig settings"},
    {"app", "/api/app", "Version, updates, where the settings are"},
    {"app/set", "/api/app/set?textsize=120", "Change settings of the program"},
    {"app/update", "/api/app/update?do=check", "Look for a new version, download it (do=download), install it and start again (do=install)"},
    {"app/quit", "/api/app/quit", "Stop everything and close the program"},
};

std::vector<std::pair<std::string, std::string>> formPairs(const std::string& form) {
    std::vector<std::pair<std::string, std::string>> out;
    for (size_t at = 0; at < form.size();) {
        size_t amp = form.find('&', at);
        if (amp == std::string::npos) amp = form.size();
        const std::string pair = form.substr(at, amp - at);
        at = amp + 1;
        if (pair.empty()) continue;
        const size_t eq = pair.find('=');
        out.push_back({urlDecode(pair.substr(0, eq)), eq == std::string::npos ? "" : urlDecode(pair.substr(eq + 1))});
    }
    return out;
}

bool wholeNumber(const std::string& s, int lo, int hi, int& out) {
    if (s.empty() || s.size() > 6 || s.find_first_not_of("0123456789") != std::string::npos) return false;
    out = std::atoi(s.c_str());
    return out >= lo && out <= hi;
}

const ApiSetting kSwitch{"on", ApiScope::Station, ApiType::OnOff, 0, 0, "", false, "", ""};

std::string joinChoices(const char* choices) {
    std::string o;
    for (const std::string& c : apiChoiceList(choices)) o += (o.empty() ? "" : "|") + c;
    return o;
}

}  // namespace

std::string apiHelp() {
    std::string o = "OnAir KAAL API\n\nSend the password as the X-Key header, or add key=PASSWORD to the address.\nservice=1 is the first service.\n"
                    "Every command answers when it is done: {\"ok\":true,\"done\":\"what happened\"} or {\"ok\":false,\"error\":\"why not\"}.\n\n";
    for (const ApiDoc& d : kApi) o += std::string(d.use) + "\n    " + d.what + "\n\n";
    for (const ApiScope scope : {ApiScope::Station, ApiScope::Service, ApiScope::Live, ApiScope::Listen, ApiScope::App}) {
        o += scope == ApiScope::Station ? "Settings for /api/set:\n" : scope == ApiScope::Service ? "\nSettings for /api/service:\n" : scope == ApiScope::Live ? "\nSettings for /api/live:\n"
           : scope == ApiScope::Listen ? "\nSettings for /api/listen/set and /api/listen/start:\n" : "\nSettings for /api/app/set:\n";
        for (const ApiSetting& s : apiSettings())
            if (s.scope == scope) o += std::string("    ") + s.name + (s.type == ApiType::OnOff ? " (on/off)" : *s.choices ? " (" + joinChoices(s.choices) + ")" : "") + ": " + s.what + "\n";
    }
    return o;
}

bool apiWait(const std::string& params, double& seconds, std::string& error) {
    seconds = -1;
    for (const auto& [k, v] : formPairs(params)) {
        int n = 0;
        if (k != "wait") continue;
        if (!wholeNumber(v, 0, 60, n)) { error = "wait must be a number of seconds from 0 to 60"; return false; }
        seconds = n;
    }
    return true;
}

bool jsonToForm(const std::string& json, std::string& form, std::string& error) {
    const Json j = Json::parse(json);
    form.clear();
    if (j.type != Json::Object) { error = "the body is not a JSON object"; return false; }
    auto add = [&](const std::string& k, const Json& v) {
        std::string t;
        if (v.type == Json::String) t = v.s;
        else if (v.type == Json::Bool) t = v.b ? "1" : "0";
        else if (v.type == Json::Number) { char b[32]; snprintf(b, sizeof b, "%.10g", v.n); t = b; }
        else if (v.type != Json::Null) { error = "'" + k + "' must be a text, a number, true or false"; return false; }
        form += (form.empty() ? "" : "&") + urlEncode(k) + "=" + urlEncode(t);
        return true;
    };
    for (const auto& [k, v] : j.o) {
        if (v.type != Json::Array) { if (!add(k, v)) return false; continue; }
        for (const Json& e : v.a) if (!add(k, e)) return false;
    }
    return true;
}

bool parseApiRequest(const std::string& command, const std::string& params, std::vector<RemoteCommand>& out, std::string& error) {
    out.clear();
    error.clear();
    const auto pairs = formPairs(params);
    const bool listens = command == "listen/set" || command == "listen/start";   // there service= is a setting: the one to listen to
    int station = 0;
    for (const auto& [k, v] : pairs) {
        int n = 0;
        if (k == "service") {
            if (!wholeNumber(v, 1, 8, n)) { error = "service must be a number from 1 to 8"; return false; }
            if (!listens) station = n - 1;
        }
    }
    double wait = 0;
    if (!apiWait(params, wait, error)) return false;
    auto common = [&](const std::string& k) { return k == "key" || k == "wait" || (k == "service" && !listens); };
    auto find = [&](const char* name) -> const std::string* {
        for (const auto& p : pairs) if (p.first == name) return &p.second;
        return nullptr;
    };
    auto only = [&](std::initializer_list<const char*> allowed) {
        for (const auto& [k, v] : pairs) {
            if (common(k)) continue;
            bool ok = false;
            for (const char* a : allowed) ok = ok || k == a;
            if (!ok) { error = "/api/" + command + " does not take '" + k + "'"; return false; }
        }
        return true;
    };
    auto add = [&](const std::string& action, const std::string& value = "", int song = -1) -> RemoteCommand& {
        RemoteCommand c;
        c.action = action; c.value = value; c.station = station; c.song = song;
        out.push_back(c);
        return out.back();
    };
    auto number = [&](const char* name, int& index) {   // counted from 1 outside, from 0 inside
        const std::string* v = find(name);
        int n = 0;
        if (!v || !wholeNumber(*v, 1, 100000, n)) { error = std::string(name) + " must be a number, 1 is the first"; return false; }
        index = n - 1;
        return true;
    };
    auto onOff = [&](const char* name, bool& on) {   // true also when it is not there: on stays as it is
        const std::string* v = find(name);
        std::string t, e;
        if (!v) return true;
        if (!apiValue(kSwitch, *v, t, e)) { error = std::string(name) + " must be on or off"; return false; }
        on = t == "1";
        return true;
    };
    // Every name=value that is left is a setting of that scope
    auto settings = [&](ApiScope scope, const std::string& action, std::initializer_list<const char*> besides = {}) {
        for (const auto& [k, v] : pairs) {
            if (common(k) || std::any_of(besides.begin(), besides.end(), [&](const char* b) { return k == b; })) continue;
            const ApiSetting* s = apiSetting(scope, k);
            if (!s) {
                error = scope == ApiScope::Service ? "a service has no '" + k + "' (see /api/help)" : "unknown setting '" + k + "' (see /api/help)";
                return false;
            }
            std::string value;
            if (!apiValue(*s, v, value, error)) return false;
            RemoteCommand& c = add(action, value);
            c.key = k;
            c.cut = s->type == ApiType::Text && value.size() < v.size();
        }
        return true;
    };
    auto needsSome = [&](const char* example) {
        if (out.empty()) error = std::string("nothing to change, for example ") + example;
        return !out.empty();
    };

    for (const char* c : {"start", "stop", "restart", "next", "previous", "clear", "widen", "testlink"})
        if (command == c) { if (!only({})) return false; add(command); return true; }
    for (const char* c : {"settings", "songs", "devices", "listen", "app"})
        if (command == c) { if (!only({})) return false; add("read").key = command; return true; }
    if (command == "rig") { if (!only({})) return false; add("read").key = command; return true; }
    if (command == "rig/tune") {
        bool on = true;
        if (!only({"on"}) || !onOff("on", on)) return false;
        add("rigtune", on ? "1" : "0");
        return true;
    }
    if (command == "rig/set") {
        if (!settings(ApiScope::App, "rigset", {"frequency", "mode"})) return false;
        for (const RemoteCommand& c : out) if (c.key.rfind("rig", 0) != 0) { error = "/api/rig/set does not take '" + c.key + "'"; return false; }
        if (const std::string* f = find("frequency")) {
            char* e = nullptr;
            const double mhz = strtod(f->c_str(), &e);
            if (f->empty() || *e != 0 || !std::isfinite(mhz) || mhz < 0.01 || mhz > 60000) { error = "frequency must be a number of MHz, for example 14.2"; return false; }
            add("rigfreq", *f);
        }
        if (const std::string* m = find("mode")) {
            if (m->empty() || m->size() > 12 || !std::all_of(m->begin(), m->end(), [](unsigned char ch) { return std::isalnum(ch) || ch == '-'; })) { error = "mode must be a short name such as USB, LSB or PKTUSB"; return false; }
            add("rigmode", *m);
        }
        return needsSome("/api/rig/set?frequency=14.2");
    }
    for (const char* c : {"listen/stop", "listen/skip", "listen/live", "app/quit"})
        if (command == c) { if (!only({})) return false; add(command); return true; }
    if (command == "set") return settings(ApiScope::Station, "set") && needsSome("/api/set?weather=Sunny");
    if (command == "service") return settings(ApiScope::Service, "service") && needsSome("/api/service?service=1&name=Rock");
    if (command == "app/set") return settings(ApiScope::App, "appset") && needsSome("/api/app/set?textsize=120");
    if (command == "listen/set") return settings(ApiScope::Listen, "listenset") && needsSome("/api/listen/set?frequency=144.8");
    if (command == "listen/start") {
        if (!settings(ApiScope::Listen, "listenset")) return false;
        add("listen/start");
        return true;
    }
    if (command == "live") {
        bool on = false;
        if (!onOff("on", on) || !settings(ApiScope::Live, "live", {"on"})) return false;
        if (find("on")) add("liveon", on ? "1" : "0");
        return needsSome("/api/live?service=1&on=1");
    }
    if (command == "nowplaying") {
        if (!only({"title", "duration", "elapsed", "next"})) return false;
        const std::string* t = find("title");
        if (!t) { error = "nowplaying needs title= (empty to clear)"; return false; }
        RemoteCommand& c = add("nowplaying", *t);
        for (const auto& [k, v] : pairs) {
            if (k == "duration") c.duration = std::max(0, std::min(65535, std::atoi(v.c_str())));
            else if (k == "elapsed") c.elapsed = std::max(0, std::min(65535, std::atoi(v.c_str())));
            else if (k == "next" && !v.empty() && c.next.size() < 8) c.next.push_back(v);
        }
        return true;
    }
    if (command == "web") {
        if (!only({"url"})) return false;
        if (!find("url")) { error = "web needs url= (empty: back to songs)"; return false; }
        add("web", *find("url"));
        return true;
    }
    if (command == "data") {
        bool on = true;
        if (!only({"on", "port"}) || !onOff("on", on)) return false;
        if (const std::string* v = find("port")) {
            int n = 0;
            if (!wholeNumber(*v, 1, 65535, n)) { error = "port must be a number from 1 to 65535"; return false; }
            add("dataport", *v);
        }
        add("datamode", on ? "1" : "0");
        return true;
    }
    if (command == "kams/messages") { if (!only({})) return false; add("listen/kams"); return true; }
    if (command == "kams/send") {
        if (!only({"text", "speed"})) return false;
        const std::string* t = find("text");
        if (!t || t->empty() || t->size() > 400) { error = "kams/send needs text=, up to 400 bytes"; return false; }
        if (const std::string* sp = find("speed")) {
            const int i = apiChoice("ultra|balanced|fast", *sp);
            if (i < 0) { error = "speed must be ultra, balanced or fast"; return false; }
            add("kamssend", *t).key = *sp;
            return true;
        }
        add("kamssend", *t);
        return true;
    }
    if (command == "send") {
        if (!only({"text"})) return false;
        const std::string* t = find("text");
        if (!t || t->empty() || t->size() > 8192) { error = "send needs text=, up to 8192 bytes"; return false; }
        add("senddata", *t);
        return true;
    }
    if (command == "talk") {
        bool on = true;
        if (!only({"on", "for"}) || !onOff("on", on)) return false;
        int sec = 0;
        if (const std::string* v = find("for")) if (!wholeNumber(*v, 1, 3600, sec)) { error = "for must be a number of seconds from 1 to 3600"; return false; }
        add("talk", on ? "1" : "0").duration = sec;
        return true;
    }
    if (command == "spotify") {
        bool on = true;
        if (!only({"connect"}) || !onOff("connect", on)) return false;
        add("spotify", on ? "1" : "0");
        return true;
    }
    if (command == "play") {
        int i = 0;
        if (!only({"song"}) || !number("song", i)) return false;
        add("play", "", i);
        return true;
    }
    if (command == "add") {
        bool all = false;
        int at = -1;
        if (!only({"file", "all", "at"}) || !onOff("all", all) || (find("at") && !number("at", at))) return false;
        if (all == (find("file") != nullptr)) { error = "add needs file= (a name from the music folder, see /api/state) or all=1"; return false; }
        if (all) add("addall").to = at;
        for (const auto& [k, v] : pairs) if (k == "file") { RemoteCommand& c = add("add", v); c.to = at < 0 ? -1 : at++; }
        return true;
    }
    if (command == "remove" || command == "move") {
        int i = 0, n = 0;
        if (command == "remove" ? !only({"song"}) : !only({"song", "to"})) return false;
        if (!number("song", i)) return false;
        if (command == "remove") { add("remove", "", i); return true; }
        const std::string* to = find("to");
        if (to && (*to == "up" || *to == "down")) { add(*to, "", i); return true; }
        if (!to || !wholeNumber(*to, 1, 100000, n)) { error = "move needs to=up, to=down or the number it gets"; return false; }
        add("moveto", "", i).to = n - 1;
        return true;
    }
    if (command == "picture") {
        if (!only({"add", "remove", "picture", "to", "for", "logo"})) return false;
        int i = 0, who = -1, n = 0;
        bool logo = false;
        if (!onOff("logo", logo)) return false;
        if (const std::string* v = find("for")) {
            if (*v == "station") who = 0;
            else if (wholeNumber(*v, 0, 8, n)) who = n;
            else { error = "for must be station or the number of a service"; return false; }
        }
        const std::string* to = find("to");
        if (const std::string* f = find("add")) {
            if (find("remove") || find("picture") || to) { error = "add a picture first, then order it"; return false; }
            RemoteCommand& c = add("picadd", *f);
            c.to = who; c.song = logo ? 1 : 0;
            return true;
        }
        if (find("remove")) {
            if (find("picture") || to || who >= 0 || find("logo")) { error = "remove= stands alone"; return false; }
            if (!number("remove", i)) return false;
            add("picremove", "", i);
            return true;
        }
        if (!find("picture") || !number("picture", i) || (!to && who < 0 && !find("logo"))) { error = "picture needs add=FILE, remove=NUMBER, or picture=NUMBER with to=, for= or logo="; return false; }
        if (who >= 0) add("picowner", "", i).to = who;
        if (find("logo")) add("piclogo", logo ? "1" : "0", i);
        if (to) {
            if (*to == "up" || *to == "down") add("picmove", *to, i);
            else if (wholeNumber(*to, 1, 100, n)) add("picmove", "", i).to = n - 1;
            else { error = "to must be up, down or a number"; return false; }
        }
        return true;
    }
    if (command == "listen/step") {
        const std::string* by = find("by");
        if (!only({"by"})) return false;
        const bool minus = by && !by->empty() && (*by)[0] == '-';
        int n = 1;
        if (by && !wholeNumber(minus ? by->substr(1) : *by, 1, 100000, n)) { error = "by must be a whole number of steps, for example 1 or -1"; return false; }
        add("listen/step").song = minus ? -n : n;
        return true;
    }
    if (command == "listen/picture") {
        int i = 0;
        if (!only({"number"}) || (find("number") && !number("number", i))) return false;
        add("listen/picture", "", i);
        return true;
    }
    if (command == "listen/file") {
        bool save = false;
        if (!only({"save"}) || !onOff("save", save)) return false;
        add("listen/file", save ? "1" : "0");
        return true;
    }
    if (command == "app/update") {
        const std::string* what = find("do");
        if (!only({"do"})) return false;
        if (!what || (*what != "check" && *what != "download" && *what != "install")) { error = "update needs do=check, do=download or do=install"; return false; }
        add("app/update", *what);
        return true;
    }
    error = "there is no command '" + command + "' (see /api/help)";
    return false;
}

std::string remoteStateJson(const RemoteState& s) {
    std::string o = "{\"onAir\":" + std::string(s.onAir ? "true" : "false") + ",\"message\":" + jsonQuote(s.message) + ",\"stations\":[";
    for (size_t i = 0; i < s.stations.size(); i++) {
        const RemoteStation& t = s.stations[i];
        o += (i ? "," : "") + std::string("{\"name\":") + jsonQuote(t.name) + ",\"callsign\":" + jsonQuote(t.callsign) + ",\"mono\":" + (t.mono ? "true" : "false") +
             ",\"follow\":" + (t.follow ? "true" : "false") + ",\"shuffle\":" + (t.shuffle ? "true" : "false") + ",\"repeat\":" + std::to_string(t.repeat) +
             ",\"source\":" + jsonQuote(t.source) + ",\"url\":" + jsonQuote(t.url) + ",\"dataPort\":" + std::to_string(t.dataPort) + ",\"status\":" + jsonQuote(t.status) +
             ",\"playing\":" + std::to_string(t.playing) + ",\"next\":" + jsonQuote(t.next) + ",\"songs\":[";
        for (size_t k = 0; k < t.songs.size(); k++) o += (k ? "," : "") + jsonQuote(t.songs[k]);
        o += "]" + t.more + "}";
    }
    auto list = [&](const char* name, const std::vector<std::string>& v) {
        o += std::string(",\"") + name + "\":[";
        for (size_t k = 0; k < v.size(); k++) o += (k ? "," : "") + jsonQuote(v[k]);
        o += "]";
    };
    o += "]";
    list("folder", s.folder);
    list("images", s.images);
    list("pictures", s.pictures);
    o += ",\"rates\":[";
    for (size_t k = 0; k < s.rates.size(); k++) o += (k ? "," : "") + std::string("[") + std::to_string(s.rates[k].first) + "," + jsonQuote(s.rates[k].second) + "]";
    o += "],\"protections\":[";
    for (size_t k = 0; k < s.protections.size(); k++) o += (k ? "," : "") + std::string("[") + std::to_string(s.protections[k].first) + "," + jsonQuote(s.protections[k].second) + "]";
    o += "],\"values\":{";
    for (size_t k = 0; k < s.values.size(); k++) o += (k ? "," : "") + jsonQuote(s.values[k].first) + ":" + jsonQuote(s.values[k].second);
    return o + "}" + s.more + "}";
}

bool parseRemoteCommand(const std::string& form, RemoteCommand& out, std::string* error) {
    out = RemoteCommand();
    if (error) *error = "unknown command";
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
    for (const char* a : {"start", "stop", "next", "previous", "add", "remove", "up", "down", "picadd", "picremove", "nowplaying"})
        if (out.action == a) return true;
    // a setting, as the newer form writes it
    const bool set = out.action == "set";
    const ApiSetting* s = nullptr;
    if (set) s = apiSetting(ApiScope::Station, out.key);
    else for (const char* a : {"name", "callsign", "mono", "follow", "shuffle", "repeat"}) if (out.action == a) s = apiSetting(ApiScope::Service, a);
    if (!s) return false;
    if (!set) { out.key = out.action; out.action = "service"; }
    if (out.key == "repeat") out.value = apiChoiceName(kApiRepeats, std::atoi(out.value.c_str()));   // 0, 1 or 2 here
    std::string value, why;
    if (!apiValue(*s, out.value, value, why)) { if (error) *error = why; return false; }
    out.value = value;
    return true;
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
    for (const char* ok : {"wav", "flac", "mp3", "ogg", "oga", "opus", "mka", "aiff", "aif", "m4a", "aac", "jpg", "jpeg", "png", "bmp", "gif", "lrc", "txt", "pdf", "md", "csv", "ics", "epub"})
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
    using Clock = std::chrono::steady_clock;
    static constexpr size_t kMaxClients = 24, kMaxWaiting = 100, kMaxBody = 65536;
    std::atomic<int> pickUpSec{10};   // the window looks several times a second; this long means it is held up (a test shortens it)

    dect2::sock_t listener = dect2::kBadSock;
    std::thread th;
    std::atomic<bool> quit{false};
    int port = 0;
    std::string password;
    std::function<void()> wake;
    std::mutex guessMu;   // one wrong password at a time: many connections do not make guessing faster
    std::mutex mu;
    std::condition_variable cv;
    // guarded by mu
    std::string folder;
    std::string state = remoteStateJson(RemoteState());
    uint64_t nextId = 1;
    std::vector<RemoteRequest> waiting;          // not taken by the window yet
    std::map<uint64_t, RemoteAnswer> answers;    // given, not sent yet
    std::set<uint64_t> callers;                  // whose connection still waits: an answer for anyone else is not kept

    static const char* statusText(int s) {
        switch (s) {
            case 200: return "200 OK";
            case 202: return "202 Accepted";
            case 400: return "400 Bad Request";
            case 401: return "401 Unauthorized";
            case 404: return "404 Not Found";
            case 409: return "409 Conflict";
            case 413: return "413 Payload Too Large";
            case 500: return "500 Internal Server Error";
            case 503: return "503 Service Unavailable";
            default: return "504 Gateway Timeout";
        }
    }
    void reply(dect2::sock_t c, int status, const std::string& type, const std::string& body) {
        const std::string all = std::string("HTTP/1.1 ") + statusText(status) + "\r\nContent-Type: " + type + "\r\nContent-Length: " + std::to_string(body.size()) +
                                "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n" + body;
        for (size_t sent = 0; sent < all.size();) {
            if (dect2::sockWait(c, true, 2000) <= 0) return;
            const long long k = dect2::sockSend(c, all.data() + sent, all.size() - sent);
            if (k <= 0) return;
            sent += (size_t)k;
        }
    }
    void reply(dect2::sock_t c, const RemoteAnswer& a, bool plain = false) {
        if (plain) reply(c, a.status, "text/plain; charset=utf-8", a.plain);
        else reply(c, a.status, a.type, a.body);
    }
    void wrongPassword(dect2::sock_t c, bool plain) {
        { std::lock_guard<std::mutex> l(guessMu); std::this_thread::sleep_for(std::chrono::milliseconds(500)); }
        RemoteAnswer a = remoteError(401, "wrong_password", "wrong password: send it as the X-Key header or key=");
        a.plain = "wrong password";
        reply(c, a, plain);
    }

    // Hands the request to the window and waits until it says what became of it.
    RemoteAnswer ask(RemoteRequest q) {
        std::unique_lock<std::mutex> l(mu);
        if (waiting.size() >= kMaxWaiting) return remoteError(503, "busy", "busy, try again");
        const uint64_t id = q.id = nextId++;
        const double more = std::max(q.waitSec, 15.0) + 10;
        waiting.push_back(std::move(q));
        callers.insert(id);
        struct Gone { std::set<uint64_t>& c; uint64_t id; ~Gone() { c.erase(id); } } gone{callers, id};   // mu is held at every return
        l.unlock();
        if (wake) wake();
        l.lock();
        auto untaken = [&] { return std::find_if(waiting.begin(), waiting.end(), [&](const RemoteRequest& w) { return w.id == id; }); };
        cv.wait_for(l, std::chrono::seconds(pickUpSec.load()), [&] { return quit || answers.count(id) || untaken() == waiting.end(); });
        if (const auto it = untaken(); it != waiting.end()) {
            waiting.erase(it);
            if (quit) return remoteError(503, "closing", "the program is closing");
            return remoteError(504, "no_answer", "The program's window did not react, so nothing was changed. Is a file window open on that computer?");
        }
        cv.wait_for(l, std::chrono::duration<double>(more), [&] { return quit || answers.count(id); });
        const auto it = answers.find(id);
        if (it == answers.end()) return quit ? remoteError(503, "closing", "the program is closing") : remoteError(504, "no_answer", "The program took the command but did not say what became of it. See /api/state.");
        RemoteAnswer a = std::move(it->second);
        answers.erase(it);
        return a;
    }

    // the rest of an upload goes straight to a file in the chosen folder
    // plain: the answer is a word or a sentence, as it was before 2.2; JSON for a caller that asks for it (Accept: application/json) or adds the song (add=1)
    void upload(dect2::sock_t c, const std::string& params, std::string have, unsigned long long length, bool plain) {
        std::string name, dir, onward;
        bool add = false;
        for (const auto& [k, v] : formPairs(params)) {
            if (k == "name") name = safeUploadName(v);
            else if (k == "add") add = v == "1" || v == "on" || v == "true" || v == "yes";
            else if (k == "service") onward = "&service=" + urlEncode(v);
        }
        if (add) plain = false;
        // a refused upload: the answer, then the rest of the file is read and thrown away (for 5 s at most). Closed with it unread, Windows
        // resets the connection and the caller never sees why.
        const auto refuse = [&](const RemoteAnswer& a, bool asPlain) {
            reply(c, a, asPlain);
            unsigned long long got = std::min<unsigned long long>(have.size(), length);
            char b[65536];
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (got < length && !quit && std::chrono::steady_clock::now() < until && dect2::sockWait(c, false, 200) > 0) {
                const long long k = dect2::sockRecv(c, b, sizeof b);
                if (k <= 0) break;
                got += (unsigned long long)k;
            }
        };
        std::vector<RemoteCommand> then;
        std::string error;
        if (add && !parseApiRequest("add", "file=" + urlEncode(name) + onward, then, error)) return refuse(remoteError(400, "bad_request", error), false);
        { std::lock_guard<std::mutex> l(mu); dir = folder; }
        if (dir.empty()) return refuse(remoteError(409, "no_folder", "Choose a music folder in the program's Settings first."), plain);
        if (name.empty()) return refuse(remoteError(400, "bad_request", "Only songs, pictures, lyrics and documents can be uploaded."), plain);
        if (length == 0 || length > (500ull << 20)) return refuse(remoteError(413, "too_large", "The file is empty or larger than 500 MB."), plain);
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
                const int w = dect2::sockWait(c, false, 100);
                if (w < 0) break;   // a socket error: it spun at full speed until the idle limit
                if (w == 0) continue;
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
            return reply(c, remoteError(500, "upload_failed", "The upload did not finish."), plain);
        }
        uploadCount++;
        const std::u8string u = to.filename().u8string();
        const std::string stored(u.begin(), u.end());
        if (add) {   // the list's answer is the answer
            RemoteRequest q;
            q.command = "add";
            q.commands = std::move(then);
            q.commands[0].value = stored;
            return reply(c, ask(std::move(q)));
        }
        RemoteAnswer a;
        a.body = "{\"ok\":true,\"done\":" + jsonQuote("Uploaded " + stored) + ",\"file\":" + jsonQuote(stored) + "}";
        reply(c, a, plain);
    }
    std::atomic<uint64_t> uploadCount{0};

    void serve(dect2::sock_t c) {
        std::string req;
        size_t headEnd = std::string::npos, want = 0;
        const auto until = Clock::now() + std::chrono::seconds(5);
        while (!quit && Clock::now() < until && req.size() < 32768 + kMaxBody) {
            if (headEnd != std::string::npos && req.size() >= headEnd + 4 + want) break;
            const int w = dect2::sockWait(c, false, 100);
            if (w < 0) return;
            if (w == 0) continue;
            char b[4096];
            const long long k = dect2::sockRecv(c, b, sizeof b);
            if (k <= 0) break;
            req.append(b, (size_t)k);
            if (headEnd != std::string::npos || (headEnd = req.find("\r\n\r\n")) == std::string::npos) continue;
            const std::string h = req.substr(0, headEnd);
            const unsigned long long length = std::strtoull(header(h, "Content-Length").c_str(), nullptr, 10);
            if (h.rfind("POST /api/upload?", 0) == 0) {
                const std::string line = h.substr(17, h.find(" HTTP") == std::string::npos ? 0 : h.find(" HTTP") - 17);
                std::string given = header(h, "X-Key");
                for (const auto& [n, v] : formPairs(line)) if (n == "key" && given.empty()) given = v;
                const bool plain = header(h, "Accept").find("json") == std::string::npos;
                if (given != password) return wrongPassword(c, plain);
                return upload(c, line, req.substr(headEnd + 4), length, plain);
            }
            if (length > kMaxBody) return reply(c, remoteError(413, "too_large", "The request is larger than 64 KB."));
            want = (size_t)length;
        }
        if (headEnd == std::string::npos || req.size() < headEnd + 4 + want) return;
        const std::string head = req.substr(0, headEnd), body = req.substr(headEnd + 4, want);
        if (head.rfind("GET / ", 0) == 0) return reply(c, 200, "text/html; charset=utf-8", kPage);
        const bool get = head.rfind("GET /api/", 0) == 0, isPost = head.rfind("POST /api/", 0) == 0;
        if (!get && !isPost) return reply(c, 404, "text/plain", "not found");
        const size_t from = get ? 9 : 10, end = head.find(' ', from);
        const std::string target = end == std::string::npos ? "" : head.substr(from, end - from);
        const size_t q = target.find('?');
        const std::string command = target.substr(0, q);
        std::string params = q == std::string::npos ? "" : target.substr(q + 1), error;
        if (command == "help") return reply(c, 200, "text/plain; charset=utf-8", apiHelp());
        const bool old = command == "do";   // before 1.4: plain text
        if (isPost && !body.empty() && !old) {
            std::string form = body;
            if (header(head, "Content-Type").find("json") != std::string::npos && !jsonToForm(body, form, error)) return reply(c, remoteError(400, "bad_request", error));
            params += (params.empty() ? "" : "&") + form;
        }
        std::string given = header(head, "X-Key");
        if (!old) for (const auto& [k, v] : formPairs(params)) if (k == "key" && given.empty()) given = v;
        if (given != password) return wrongPassword(c, old);
        if (command == "state") {
            std::string s;
            { std::lock_guard<std::mutex> l(mu); s = state; }
            return reply(c, 200, "application/json", s);
        }
        RemoteRequest r;
        r.command = command;
        if (old) {
            r.commands.resize(1);
            if (!isPost || !parseRemoteCommand(body, r.commands[0], &error)) return reply(c, remoteError(400, "bad_request", isPost ? error : "send it as a POST"), true);
            r.waitSec = 0;   // it never waited for the signal
        } else if (!parseApiRequest(command, params, r.commands, error) || !apiWait(params, r.waitSec, error))
            return reply(c, remoteError(400, "bad_request", error));
        reply(c, ask(std::move(r)), old);
    }

    // One thread for each connection: a caller that waits for a start, or uploads an album, holds up nobody else.
    struct Client { std::thread th; std::shared_ptr<std::atomic<bool>> done = std::make_shared<std::atomic<bool>>(false); };
    void run() {
        std::list<Client> clients;
        while (!quit) {
            for (auto it = clients.begin(); it != clients.end();)
                if (it->done->load()) { it->th.join(); it = clients.erase(it); } else ++it;
            if (dect2::sockWait(listener, false, 200) <= 0) continue;
            const dect2::sock_t c = accept(listener, nullptr, nullptr);
            if (c == dect2::kBadSock) continue;
            if (clients.size() >= kMaxClients) { reply(c, remoteError(503, "busy", "busy, try again")); dect2::sockClose(c); continue; }
            Client& n = clients.emplace_back();
            n.th = std::thread([this, c, done = n.done] { serve(c); dect2::sockClose(c); *done = true; });
        }
        for (Client& n : clients) n.th.join();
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
    { std::lock_guard<std::mutex> l(p_->mu); p_->quit = true; }
    p_->cv.notify_all();
    if (p_->th.joinable()) p_->th.join();
    if (p_->listener != dect2::kBadSock) dect2::sockClose(p_->listener);
    p_->listener = dect2::kBadSock;
    std::lock_guard<std::mutex> l(p_->mu);
    p_->waiting.clear();
    p_->answers.clear();
}

bool RemoteServer::running() const { return p_->listener != dect2::kBadSock; }
void RemoteServer::setPickUpSeconds(int s) { p_->pickUpSec = std::max(1, s); }
uint64_t RemoteServer::uploads() const { return p_->uploadCount.load(); }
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

std::vector<RemoteRequest> RemoteServer::takeRequests() {
    std::vector<RemoteRequest> o;
    { std::lock_guard<std::mutex> l(p_->mu); o.swap(p_->waiting); }
    if (!o.empty()) p_->cv.notify_all();
    return o;
}

void RemoteServer::answer(uint64_t id, const RemoteAnswer& a) {
    { std::lock_guard<std::mutex> l(p_->mu); if (p_->callers.count(id)) p_->answers[id] = a; }
    p_->cv.notify_all();
}

void RemoteServer::setWake(std::function<void()> fn) { p_->wake = std::move(fn); }

}  // namespace kaalapp
