#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Shared by the desktop updater and the unsigned iOS release browser.
// No dependency on the desktop network stack or its JSON library.
namespace crossdesk::updates::catalog {

struct Version {
  std::array<std::string_view, 3> core;
  std::string_view prerelease;
};

inline bool IsDigit(char ch) { return ch >= '0' && ch <= '9'; }

inline bool IsNumeric(std::string_view text) {
  return !text.empty() && text.find_first_not_of("0123456789") == text.npos;
}

inline bool ValidNumber(std::string_view text) {
  return IsNumeric(text) && (text.size() == 1 || text.front() != '0');
}

inline bool ValidIdentifiers(std::string_view ids, bool prerelease) {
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

inline bool ParseVersion(std::string_view text, Version& version) {
  if (text.size() > 255) return false;
  if (!text.empty() && text.front() == 'v') text.remove_prefix(1);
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

inline int CompareNumber(std::string_view lhs, std::string_view rhs) {
  if (lhs.size() != rhs.size()) return lhs.size() < rhs.size() ? -1 : 1;
  return lhs.compare(rhs);
}

inline int Compare(const Version& lhs, const Version& rhs) {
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

inline bool IsValidVersion(std::string_view tag) {
  Version version;
  return ParseVersion(tag, version);
}

// GitHub uses UTC, down to seconds, on both the release page and in its API.
// Use an order-preserving key. Missing or malformed evidence is never "new".
inline uint64_t PublicationTime(std::string_view text) {
  if (text.size() != 20 || text[4] != '-' || text[7] != '-' || text[10] != 'T' ||
      text[13] != ':' || text[16] != ':' || text[19] != 'Z') return 0;
  uint64_t key = 0;
  for (size_t i = 0; i < 19; ++i) {
    if (i == 4 || i == 7 || i == 10 || i == 13 || i == 16) continue;
    if (!IsDigit(text[i])) return 0;
    key = key * 10 + (text[i] - '0');
  }
  const auto year = key / 10000000000ULL;
  const auto month = key / 100000000 % 100;
  const auto day = key / 1000000 % 100;
  const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
  const int days[] = {0, 31, leap ? 29 : 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (!year || !month || month > 12 || !day || day > uint64_t(days[month]) ||
      key / 10000 % 100 >= 24 || key / 100 % 100 >= 60 || key % 100 >= 60) return 0;
  return key;
}

// CI appends -pre.<run>.<attempt> or .pre.<run>.<attempt> to an existing
// prerelease. Older builds sometimes omitted the attempt.
inline bool IsWorkflowBuild(std::string_view pre) {
  const auto prefix = pre.rfind(".pre.");
  if (prefix != pre.npos) pre.remove_prefix(prefix + 1);
  if (pre.substr(0, 4) != "pre.") return false;
  pre.remove_prefix(4);
  const auto dot = pre.find('.');
  return ValidNumber(pre.substr(0, dot)) &&
         (dot == pre.npos || ValidNumber(pre.substr(dot + 1)));
}

inline bool RequiresPublicationOrder(const Version& a, const Version& b) {
  return a.core == b.core &&
         ((a.prerelease.empty() && IsWorkflowBuild(b.prerelease)) ||
          (b.prerelease.empty() && IsWorkflowBuild(a.prerelease)));
}

inline bool IsUpgrade(const Version& candidate, uint64_t published,
                      const Version& current, uint64_t installed) {
  if (RequiresPublicationOrder(candidate, current))
    return installed && published > installed;
  return Compare(candidate, current) > 0;
}

struct Release {
  std::string tag;
  bool prerelease = false;
  uint64_t published = 0;
  size_t source_index = 0;
};
using Tags = std::vector<Release>;

struct Selection {
  Tags updates;
  uint64_t installed = 0;
  bool missing_dates = false;
};

inline Selection SelectUpdates(std::string_view current, bool beta, const Tags& tags) {
  Selection result;
  Version local;
  if (!ParseVersion(current, local)) return result;
  // Look up the installed build before applying channel or package filters.
  // It may be on another page, or itself be excluded by a channel change.
  for (const auto& tag : tags) {
    Version v;
    if (tag.published && ParseVersion(tag.tag, v) && Compare(v, local) == 0) {
      result.installed = tag.published;
      break;
    }
  }

  struct Candidate {
    Version version;
    const Release* release;
  };
  std::vector<Candidate> ranked;
  for (const auto& tag : tags) {
    Version v;
    if (!ParseVersion(tag.tag, v) ||
        (!beta && (tag.prerelease || !v.prerelease.empty()))) continue;
    if (RequiresPublicationOrder(v, local) && (!result.installed || !tag.published))
      result.missing_dates = true;
    if (IsUpgrade(v, tag.published, local, result.installed))
      ranked.push_back({v, &tag});
  }

  // A retried older run can be published after a newer run. Keep the
  // numeric SemVer order transitive, then position each final release
  // behind the leading workflow builds known to have followed it.
  std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
    return Compare(a.version, b.version) > 0;
  });
  for (auto first = ranked.begin(); first != ranked.end();) {
    auto end = first + 1;
    while (end != ranked.end() && end->version.core == first->version.core) ++end;
    if (first->version.prerelease.empty()) {
      auto preview = first + 1;
      while (preview != end && preview->version.prerelease.empty()) ++preview;
      auto cut = preview;
      while (cut != end && IsUpgrade(cut->version, cut->release->published,
                                    first->version, first->release->published)) ++cut;
      std::rotate(first, preview, cut);
    }
    first = end;
  }
  for (const auto& item : ranked) {
    if (result.updates.empty() || result.updates.back().tag != item.release->tag)
      result.updates.push_back(*item.release);
  }
  return result;
}

}  // namespace crossdesk::updates::catalog
