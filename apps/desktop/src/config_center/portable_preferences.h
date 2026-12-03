#ifndef FARLINK_PORTABLE_PREFERENCES_H_
#define FARLINK_PORTABLE_PREFERENCES_H_

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <vector>

namespace crossdesk::portable_preferences {
using Json = nlohmann::json;
inline constexpr char kFormat[] = "farlink-preferences";
inline constexpr int kVersion = 1;

class Invalid : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

inline void Require(bool condition, const char* field) {
  if (!condition) throw Invalid(field);
}

inline Json Parse(std::string_view bytes) {
  // The grammar has a small fixed depth and forbids duplicate members.
  std::array<std::unordered_set<std::string>, 10> members;
  Require(bytes.find('\0') == std::string_view::npos, "Invalid settings document");
  return Json::parse(bytes.begin(), bytes.end(), [&](int depth, Json::parse_event_t event, Json& value) {
    Require(depth >= 0 && depth < static_cast<int>(members.size()),
            "Settings document is nested too deeply");
    if (event == Json::parse_event_t::object_start) {
      Require(depth + 1 < static_cast<int>(members.size()), "Settings document is nested too deeply");
      members[depth + 1].clear();
    }
    if (event == Json::parse_event_t::key)
      Require(members[depth].insert(value.get_ref<const std::string&>()).second,
              "Duplicate settings field");
    return true;
  });
}

inline int Integer(const Json& json, int minimum, int maximum, const char* field) {
  Require(json.is_number_integer(), field);
  if (json.is_number_unsigned())
    Require(json.get<std::uint64_t>() <= static_cast<std::uint64_t>(maximum), field);
  const auto value = json.get<std::int64_t>();
  Require(value >= minimum && value <= maximum, field);
  return static_cast<int>(value);
}

inline bool Boolean(const Json& json, const char* field) {
  Require(json.is_boolean(), field);
  return json.get<bool>();
}

inline float Number(const Json& json, float minimum, float maximum, const char* field) {
  Require(json.is_number(), field);
  const auto value = json.get<double>();
  Require(std::isfinite(value) && value >= minimum && value <= maximum, field);
  return static_cast<float>(value);
}

template <typename T> T Read(const T& value) { return value; }
template <typename T> T Read(const std::atomic<T>& value) { return value.load(); }

// A single traversal chooses the portable fields. The reader stages both
// their typed values and their canonical INI writes without mutating either.
class Codec {
 public:
  using Setting = std::pair<const char*, std::string>;

  explicit Codec(const Json* input) : input_(input) {
    if (input_) Require(input_->is_object(), "Invalid settings object");
  }

  template <typename Live, typename Validate>
  void Scalar(const char* key, Live& live, Validate validate) {
    using T = decltype(Read(live));
    if (!input_) {
      if constexpr (std::is_enum_v<T>) output_[key] = static_cast<int>(Read(live));
      else output_[key] = Read(live);
      return;
    }
    auto value = validate(Member(key));
    Write(key, Json(value).dump());
    Publish(live, static_cast<T>(value));
  }

  template <typename Live>
  void BooleanField(const char* key, Live& live) {
    Scalar(key, live, [key](const Json& value) { return Boolean(value, key); });
  }

  template <typename Live>
  void IntegerField(const char* key, Live& live, int minimum, int maximum) {
    Scalar(key, live, [=](const Json& value) { return Integer(value, minimum, maximum, key); });
  }

  template <typename T, typename Encode, typename Decode>
  void Object(const char* key, const char* stored_key, T& live,
              Encode encode, Decode decode) {
    if (!input_) {
      output_[key] = encode(live);
      return;
    }
    auto value = decode(Member(key));
    Write(stored_key, encode(value).dump());
    Publish(live, std::move(value));
  }

  const Json& Member(const char* key) {
    const auto entry = input_->find(key);
    Require(entry != input_->end(), key);
    ++read_fields_;
    return *entry;
  }
  void CheckComplete() const {
    Require(input_->size() == read_fields_, "Unsupported settings field");
  }
  Json& Output() { return output_; }
  bool Importing() const { return input_ != nullptr; }
  const std::vector<Setting>& Settings() const { return settings_; }
  void Write(const char* key, std::string value) {
    settings_.emplace_back(key, std::move(value));
  }
  template <typename T, typename U>
  void Publish(T& live, U value) {
    publish_.emplace_back([&live, value = std::move(value)]() mutable {
      live = std::move(value);
    });
  }
  void Commit() {
    for (auto& publish : publish_) publish();
  }

 private:
  const Json* input_;
  Json output_ = Json::object();
  std::size_t read_fields_ = 0;
  std::vector<Setting> settings_;
  std::vector<std::function<void()>> publish_;
};
}  // namespace crossdesk::portable_preferences

#endif
