#include "release_check.h"

#include <array>

#include <nlohmann/json.hpp>

namespace crossdesk::updates {
namespace {

constexpr std::string_view kReleasePage =
    "https://github.com/R0smontis/farlink/releases/tag/";

struct Version {
  std::array<std::string_view, 3> core;
  std::string_view prerelease;
};

bool IsDigit(char ch) { return ch >= '0' && ch <= '9'; }

bool IsNumeric(std::string_view text) {
  return !text.empty() && text.find_first_not_of("0123456789") == text.npos;
}

bool ValidNumber(std::string_view text) {
  return IsNumeric(text) && (text.size() == 1 || text.front() != '0');
}

bool ValidIdentifiers(std::string_view ids, bool prerelease) {
  for (;;) {
    const auto dot = ids.find('.');
    const auto id = ids.substr(0, dot);
    if (id.empty()) return false;
    for (char ch : id) {
      if (!IsDigit(ch) && ch != '-' && !(ch >= 'A' && ch <= 'Z') &&
          !(ch >= 'a' && ch <= 'z')) return false;
    }
    if (prerelease && IsNumeric(id) && !ValidNumber(id)) return false;
    if (dot == ids.npos) return true;
    ids.remove_prefix(dot + 1);
  }
}

bool ParseVersion(std::string_view text, Version& version) {
  if (text.size() > 255) return false;
  if (text.starts_with('v')) text.remove_prefix(1);
  const auto build = text.find('+');
  if (build != text.npos) {
    if (!ValidIdentifiers(text.substr(build + 1), false)) return false;
    text = text.substr(0, build);
  }
  const auto pre = text.find('-');
  if (pre != text.npos) {
    version.prerelease = text.substr(pre + 1);
    if (!ValidIdentifiers(version.prerelease, true)) return false;
    text = text.substr(0, pre);
  }
  for (size_t i = 0; i < version.core.size(); ++i) {
    const auto dot = text.find('.');
    if ((dot == text.npos) != (i == version.core.size() - 1)) return false;
    const auto part = text.substr(0, dot);
    if (!ValidNumber(part)) return false;
    version.core[i] = part;
    if (dot != text.npos) text.remove_prefix(dot + 1);
  }
  return true;
}

int CompareNumber(std::string_view lhs, std::string_view rhs) {
  if (lhs.size() != rhs.size()) return lhs.size() < rhs.size() ? -1 : 1;
  return lhs.compare(rhs);
}

int Compare(const Version& lhs, const Version& rhs) {
  for (size_t i = 0; i < lhs.core.size(); ++i) {
    if (const int order = CompareNumber(lhs.core[i], rhs.core[i])) return order;
  }
  auto a = lhs.prerelease;
  auto b = rhs.prerelease;
  if (a.empty() || b.empty()) return int(a.empty()) - int(b.empty());
  while (!a.empty() && !b.empty()) {
    const auto a_dot = a.find('.');
    const auto b_dot = b.find('.');
    const auto a_id = a.substr(0, a_dot);
    const auto b_id = b.substr(0, b_dot);
    const bool a_numeric = IsNumeric(a_id);
    const bool b_numeric = IsNumeric(b_id);
    if (a_numeric != b_numeric) return a_numeric ? -1 : 1;
    const int order = a_numeric ? CompareNumber(a_id, b_id) : a_id.compare(b_id);
    if (order) return order;
    a.remove_prefix(a_dot == a.npos ? a.size() : a_dot + 1);
    b.remove_prefix(b_dot == b.npos ? b.size() : b_dot + 1);
  }
  return int(b.empty()) - int(a.empty());
}

bool IsReleasePage(std::string_view url, std::string_view tag) {
  if (!url.starts_with(kReleasePage)) return false;
  url.remove_prefix(kReleasePage.size());
  if (url == tag) return true;
  // GitHub can percent-encode the build metadata separator in the path.
  const auto plus = tag.find('+');
  return plus != tag.npos && url.size() == tag.size() + 2 &&
         url.substr(0, plus) == tag.substr(0, plus) &&
         url.substr(plus, 3) == "%2B" && url.substr(plus + 3) == tag.substr(plus + 1);
}

}  // namespace

CheckResult SelectRelease(std::string_view current_version, std::string_view json) {
  Version current;
  if (!ParseVersion(current_version, current))
    return {.error = CheckError::invalid_version};

  const auto releases = nlohmann::json::parse(json, nullptr, false);
  if (!releases.is_array()) return {.error = CheckError::invalid_response};

  const bool accepts_prereleases = !current.prerelease.empty();
  Version highest = current;
  std::string_view tag, url;
  for (const auto& release : releases) {
    if (!release.is_object()) continue;
    const auto draft = release.find("draft");
    const auto prerelease = release.find("prerelease");
    const auto tag_name = release.find("tag_name");
    const auto html_url = release.find("html_url");
    if (draft == release.end() || !draft->is_boolean() || draft->get<bool>() ||
        prerelease == release.end() || !prerelease->is_boolean() ||
        tag_name == release.end() || !tag_name->is_string() ||
        html_url == release.end() || !html_url->is_string()) continue;

    const auto& candidate = tag_name->get_ref<const std::string&>();
    Version version;
    if (!ParseVersion(candidate, version) ||
        (!accepts_prereleases && (!version.prerelease.empty() || prerelease->get<bool>())) ||
        Compare(version, highest) <= 0) continue;
    const auto& page = html_url->get_ref<const std::string&>();
    if (!IsReleasePage(page, candidate)) continue;
    highest = version;
    tag = candidate;
    url = page;
  }
  return {.tag = std::string(tag), .release_url = std::string(url)};
}

}  // namespace crossdesk::updates
