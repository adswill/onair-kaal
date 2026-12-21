// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// TRIMMED COPY, test-only: the Json value and parseJson of OnAir's core/include/dect2/mcp/mcp.h (branch pub/feat54-kalink).
// The MCP server, the stdio and HTTP transports and the remote-control host are left out; the KA Link client needs only the Json.
#pragma once
#include <string>
#include <utility>
#include <vector>

namespace dect2 {
namespace mcp {

// ---- a small JSON value (full JSON, unlike parseFlatJson)
struct Json {
    enum Kind { Null, Bool, Num, Str, Arr, Obj };
    Kind kind = Null;
    bool b = false;
    double num = 0;
    std::string str;
    std::vector<Json> arr;
    std::vector<std::pair<std::string, Json>> obj;   // keys in order

    Json() = default;
    static Json null() { return Json(); }
    static Json boolean(bool v) { Json j; j.kind = Bool; j.b = v; return j; }
    static Json number(double v) { Json j; j.kind = Num; j.num = v; return j; }
    static Json string(std::string v) { Json j; j.kind = Str; j.str = std::move(v); return j; }
    static Json array() { Json j; j.kind = Arr; return j; }
    static Json object() { Json j; j.kind = Obj; return j; }

    bool isNull() const { return kind == Null; }
    bool isObj() const { return kind == Obj; }
    bool isArr() const { return kind == Arr; }
    bool isStr() const { return kind == Str; }
    bool isNum() const { return kind == Num; }
    bool isBool() const { return kind == Bool; }
    const Json* get(const std::string& key) const;       // nullptr when not an object or no such key
    Json& set(const std::string& key, Json v);           // object: replace or append
    Json& push(Json v) { arr.push_back(std::move(v)); return *this; }
    double numOr(const std::string& key, double d) const;
    std::string strOr(const std::string& key, const std::string& d = std::string()) const;
    bool boolOr(const std::string& key, bool d) const;
    bool has(const std::string& key) const { return get(key) != nullptr; }
    std::string dump() const;                              // compact JSON
    // Convenience builders
    Json& setNum(const std::string& k, double v) { return set(k, number(v)); }
    Json& setStr(const std::string& k, const std::string& v) { return set(k, string(v)); }
    Json& setBool(const std::string& k, bool v) { return set(k, boolean(v)); }
};

// Parses one JSON value (depth at most 32, text at most 4 MB). false: malformed, `err` says where.
bool parseJson(const std::string& text, Json& out, std::string& err);

} // namespace mcp
} // namespace dect2
