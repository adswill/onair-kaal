// KA Link: minimal JSON value, reader and writer. CC0 1.0.
#pragma once
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace kalink {

class Json {
 public:
  enum Type { Null, Bool, Num, Str, Arr, Obj };
  Json() {}
  Json(std::nullptr_t) {}
  Json(bool b) : t_(Bool), b_(b) {}
  template <class T, class = typename std::enable_if<std::is_arithmetic<T>::value && !std::is_same<T, bool>::value>::type>
  Json(T v) : t_(Num), n_(static_cast<double>(v)) {}
  Json(const char* s) : t_(Str), s_(s) {}
  Json(std::string s) : t_(Str), s_(std::move(s)) {}
  static Json array() { Json j; j.t_ = Arr; return j; }
  static Json object() { Json j; j.t_ = Obj; return j; }

  Type type() const { return t_; }
  bool is_null() const { return t_ == Null; }
  bool is_bool() const { return t_ == Bool; }
  bool is_num() const { return t_ == Num; }
  bool is_str() const { return t_ == Str; }
  bool is_arr() const { return t_ == Arr; }
  bool is_obj() const { return t_ == Obj; }

  bool as_bool(bool def = false) const { return t_ == Bool ? b_ : def; }
  double as_num(double def = 0) const { return t_ == Num ? n_ : def; }
  long long as_int(long long def = 0) const { return t_ == Num ? static_cast<long long>(n_) : def; }
  const std::string& as_str() const { return t_ == Str ? s_ : empty_string(); }
  std::string as_str(const std::string& def) const { return t_ == Str ? s_ : def; }

  // Object access. Missing keys read as null; set() adds or replaces.
  const Json& operator[](const std::string& key) const;
  const Json* find(const std::string& key) const;
  bool contains(const std::string& key) const { return find(key) != nullptr; }
  Json& set(const std::string& key, Json v);
  const std::vector<std::pair<std::string, Json>>& members() const { return obj_; }
  // Array access.
  Json& push(Json v) { if (t_ != Arr) { *this = array(); } arr_.push_back(std::move(v)); return *this; }
  size_t size() const { return t_ == Arr ? arr_.size() : t_ == Obj ? obj_.size() : 0; }
  const Json& at(size_t i) const;
  const std::vector<Json>& items() const { return arr_; }

  std::string dump() const;
  // Parses a complete document. Returns false and fills *err on error.
  static bool parse(const std::string& text, Json& out, std::string* err = nullptr);

 private:
  static const std::string& empty_string();
  void dump_to(std::string& out) const;
  Type t_ = Null;
  bool b_ = false;
  double n_ = 0;
  std::string s_;
  std::vector<Json> arr_;
  std::vector<std::pair<std::string, Json>> obj_;
};

}  // namespace kalink
