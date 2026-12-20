// CC0 1.0
#include "kalink/json.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace kalink {

const std::string& Json::empty_string() { static const std::string e; return e; }

const Json* Json::find(const std::string& key) const {
  if (t_ != Obj) return nullptr;
  for (auto& kv : obj_) if (kv.first == key) return &kv.second;
  return nullptr;
}
const Json& Json::operator[](const std::string& key) const {
  static const Json null_json;
  const Json* p = find(key);
  return p ? *p : null_json;
}
const Json& Json::at(size_t i) const {
  static const Json null_json;
  return (t_ == Arr && i < arr_.size()) ? arr_[i] : null_json;
}
Json& Json::set(const std::string& key, Json v) {
  if (t_ != Obj) *this = object();
  for (auto& kv : obj_) if (kv.first == key) { kv.second = std::move(v); return *this; }
  obj_.emplace_back(key, std::move(v));
  return *this;
}

static void put_string(std::string& out, const std::string& s) {
  out += '"';
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); out += b; }
        else out += static_cast<char>(c);
    }
  }
  out += '"';
}

void Json::dump_to(std::string& out) const {
  switch (t_) {
    case Null: out += "null"; break;
    case Bool: out += b_ ? "true" : "false"; break;
    case Num: {
      char b[40];
      if (!std::isfinite(n_)) out += "null";
      else if (n_ == std::floor(n_) && std::fabs(n_) < 1e15) { std::snprintf(b, sizeof b, "%.0f", n_); out += b; }
      else { std::snprintf(b, sizeof b, "%.17g", n_); out += b; }
      break;
    }
    case Str: put_string(out, s_); break;
    case Arr: {
      out += '[';
      for (size_t i = 0; i < arr_.size(); i++) { if (i) out += ','; arr_[i].dump_to(out); }
      out += ']';
      break;
    }
    case Obj: {
      out += '{';
      bool first = true;
      for (auto& kv : obj_) { if (!first) out += ','; first = false; put_string(out, kv.first); out += ':'; kv.second.dump_to(out); }
      out += '}';
      break;
    }
  }
}
std::string Json::dump() const { std::string s; dump_to(s); return s; }

namespace {
struct Parser {
  const std::string& s;
  size_t i = 0;
  std::string err;
  explicit Parser(const std::string& str) : s(str) {}
  bool fail(const char* m) { if (err.empty()) err = std::string(m) + " at " + std::to_string(i); return false; }
  void ws() { while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++; }
  static void utf8(std::string& o, unsigned cp) {
    if (cp < 0x80) o += static_cast<char>(cp);
    else if (cp < 0x800) { o += static_cast<char>(0xC0 | (cp >> 6)); o += static_cast<char>(0x80 | (cp & 63)); }
    else if (cp < 0x10000) { o += static_cast<char>(0xE0 | (cp >> 12)); o += static_cast<char>(0x80 | ((cp >> 6) & 63)); o += static_cast<char>(0x80 | (cp & 63)); }
    else { o += static_cast<char>(0xF0 | (cp >> 18)); o += static_cast<char>(0x80 | ((cp >> 12) & 63)); o += static_cast<char>(0x80 | ((cp >> 6) & 63)); o += static_cast<char>(0x80 | (cp & 63)); }
  }
  bool hex4(unsigned& v) {
    if (i + 4 > s.size()) return fail("bad \\u");
    v = 0;
    for (int k = 0; k < 4; k++) {
      char c = s[i++]; v <<= 4;
      if (c >= '0' && c <= '9') v |= c - '0';
      else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
      else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
      else return fail("bad \\u");
    }
    return true;
  }
  bool str(std::string& o) {
    if (i >= s.size() || s[i] != '"') return fail("expected string");
    i++;
    while (i < s.size()) {
      unsigned char c = s[i++];
      if (c == '"') return true;
      if (c < 0x20) return fail("control char in string");
      if (c != '\\') { o += static_cast<char>(c); continue; }
      if (i >= s.size()) break;
      char e = s[i++];
      switch (e) {
        case '"': o += '"'; break;
        case '\\': o += '\\'; break;
        case '/': o += '/'; break;
        case 'b': o += '\b'; break;
        case 'f': o += '\f'; break;
        case 'n': o += '\n'; break;
        case 'r': o += '\r'; break;
        case 't': o += '\t'; break;
        case 'u': {
          unsigned cp;
          if (!hex4(cp)) return false;
          if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < s.size() && s[i] == '\\' && s[i + 1] == 'u') {
            i += 2; unsigned lo;
            if (!hex4(lo)) return false;
            if (lo >= 0xDC00 && lo < 0xE000) cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); else cp = 0xFFFD;
          } else if (cp >= 0xD800 && cp < 0xE000) cp = 0xFFFD;
          utf8(o, cp);
          break;
        }
        default: return fail("bad escape");
      }
    }
    return fail("unterminated string");
  }
  bool value(Json& out, int depth) {
    if (depth > 64) return fail("too deep");
    ws();
    if (i >= s.size()) return fail("unexpected end");
    char c = s[i];
    if (c == '{') {
      i++; out = Json::object(); ws();
      if (i < s.size() && s[i] == '}') { i++; return true; }
      for (;;) {
        ws(); std::string k; if (!str(k)) return false;
        ws(); if (i >= s.size() || s[i] != ':') return fail("expected :"); i++;
        Json v; if (!value(v, depth + 1)) return false;
        out.set(k, std::move(v));
        ws(); if (i >= s.size()) return fail("unexpected end");
        if (s[i] == ',') { i++; continue; }
        if (s[i] == '}') { i++; return true; }
        return fail("expected , or }");
      }
    }
    if (c == '[') {
      i++; out = Json::array(); ws();
      if (i < s.size() && s[i] == ']') { i++; return true; }
      for (;;) {
        Json v; if (!value(v, depth + 1)) return false;
        out.push(std::move(v));
        ws(); if (i >= s.size()) return fail("unexpected end");
        if (s[i] == ',') { i++; continue; }
        if (s[i] == ']') { i++; return true; }
        return fail("expected , or ]");
      }
    }
    if (c == '"') { std::string t; if (!str(t)) return false; out = Json(std::move(t)); return true; }
    if (s.compare(i, 4, "true") == 0) { i += 4; out = Json(true); return true; }
    if (s.compare(i, 5, "false") == 0) { i += 5; out = Json(false); return true; }
    if (s.compare(i, 4, "null") == 0) { i += 4; out = Json(); return true; }
    if (c == '-' || (c >= '0' && c <= '9')) {
      const char* b = s.c_str() + i; char* e = nullptr;
      double d = std::strtod(b, &e);
      if (e == b) return fail("bad number");
      i += static_cast<size_t>(e - b);
      out = Json(d);
      return true;
    }
    return fail("unexpected character");
  }
};
}  // namespace

bool Json::parse(const std::string& text, Json& out, std::string* err) {
  Parser p(text);
  Json v;
  bool ok = p.value(v, 0);
  if (ok) { p.ws(); if (p.i != text.size()) { ok = false; p.fail("trailing data"); } }
  if (!ok) { if (err) *err = p.err; return false; }
  out = std::move(v);
  return true;
}

}  // namespace kalink
