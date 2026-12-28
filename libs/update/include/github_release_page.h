#pragma once

#include <optional>

#include "release_order.h"

namespace crossdesk::updates::catalog {

inline constexpr char kReleasesWebPath[] = "/R0smontis/farlink/releases";
inline constexpr std::string_view kReleasePagePath = "/R0smontis/farlink/releases/tag/";
inline constexpr std::string_view kReleaseDownloadPath = "/R0smontis/farlink/releases/download/";
inline constexpr std::string_view kGitHubOrigin = "https://github.com";
inline constexpr size_t kMaximumReleases = 100;

// Read only quoted attributes of actual opening elements. Do not interpret
// entities, comments or CDATA as release links.
inline std::optional<std::string_view> NextOpeningElement(
    std::string_view text, std::string_view name, size_t& cursor) {
  while (cursor < text.size()) {
    const auto begin = text.find('<', cursor);
    if (begin == text.npos) break;
    const auto rest = text.substr(begin);
    const bool comment = rest.substr(0, 4) == "<!--";
    if (comment || rest.substr(0, 9) == "<![CDATA[") {
      const std::string_view closer = comment ? "-->" : "]]>";
      const auto end = text.find(closer, begin + 4);
      if (end == text.npos) break;
      cursor = end + closer.size();
      continue;
    }
    char quote = 0;
    size_t end = begin + 1;
    for (; end < text.size(); ++end) {
      const char ch = text[end];
      if (quote != 0) {
        if (ch == quote) quote = 0;
      } else if (ch == '\'' || ch == '"') {
        quote = ch;
      } else if (ch == '>') {
        break;
      }
    }
    if (end == text.size()) break;
    cursor = end + 1;
    const auto element = text.substr(begin + 1, end - begin - 1);
    const auto type = element.substr(0, element.find_first_of(" \t\r\n/"));
    if (type == "script" || type == "style") {
      const std::string_view closing = type == "script" ? "</script>" : "</style>";
      const auto close = text.find(closing, cursor);
      if (close == text.npos) break;
      cursor = close + closing.size();
      continue;
    }
    if (element.substr(0, name.size()) == name && element.size() > name.size() &&
        std::string_view(" \t\r\n/").find(element[name.size()]) != text.npos) {
      return element.substr(name.size());
    }
    if (element == name) return std::string_view{};
  }
  cursor = text.size();
  return std::nullopt;
}

inline std::optional<std::string_view> QuotedAttribute(
    std::string_view attributes, std::string_view name) {
  while (!attributes.empty()) {
    const auto first = attributes.find_first_not_of(" \t\r\n");
    if (first == attributes.npos) break;
    attributes.remove_prefix(first);
    const auto end = attributes.find_first_of(" \t\r\n=/");
    if (end == attributes.npos || end == 0) break;
    const auto key = attributes.substr(0, end);
    attributes.remove_prefix(end);
    const auto equals = attributes.find_first_not_of(" \t\r\n");
    if (equals == attributes.npos) break;
    if (attributes[equals] != '=') continue;  // Boolean HTML attribute.
    attributes.remove_prefix(equals + 1);
    const auto value = attributes.find_first_not_of(" \t\r\n");
    if (value == attributes.npos ||
        (attributes[value] != '\'' && attributes[value] != '"')) break;
    const char quote = attributes[value];
    attributes.remove_prefix(value + 1);
    const auto close = attributes.find(quote);
    if (close == attributes.npos) break;
    if (key == name) return attributes.substr(0, close);
    attributes.remove_prefix(close + 1);
  }
  return std::nullopt;
}

inline std::optional<std::string> ReleaseTagFromUrl(std::string_view url) {
  if (url.substr(0, kGitHubOrigin.size()) == kGitHubOrigin) url.remove_prefix(kGitHubOrigin.size());
  if (url.substr(0, kReleasePagePath.size()) != kReleasePagePath) return std::nullopt;
  url.remove_prefix(kReleasePagePath.size());
  if (url.empty() || url.size() > 3 * 255) return std::nullopt;
  std::string tag;
  for (size_t i = 0; i < url.size(); ++i) {
    if (url[i] == '%' && i + 2 < url.size() && url[i + 1] == '2' &&
        (url[i + 2] == 'B' || url[i + 2] == 'b')) {
      tag += '+';
      i += 2;
    } else {
      tag += url[i];
    }
  }
  if (!IsValidVersion(tag)) return std::nullopt;
  return tag;
}

inline Tags AtomTags(std::string_view body) {
  Tags tags;
  size_t cursor = 0;
  const auto feed = NextOpeningElement(body, "feed", cursor);
  if (!feed || QuotedAttribute(*feed, "xmlns") != "http://www.w3.org/2005/Atom")
    return {};
  const auto feed_end = body.find("</feed>", cursor);
  if (feed_end == body.npos) return {};
  const auto entries = body.substr(0, feed_end);
  while (tags.size() < kMaximumReleases && NextOpeningElement(entries, "entry", cursor)) {
    const auto end = entries.find("</entry>", cursor);
    if (end == entries.npos) return {};
    const auto entry = entries.substr(cursor, end - cursor);
    size_t link_cursor = 0;
    while (const auto link = NextOpeningElement(entry, "link", link_cursor)) {
      if (QuotedAttribute(*link, "rel") != "alternate") continue;
      const auto href = QuotedAttribute(*link, "href");
      if (!href) continue;
      if (auto tag = ReleaseTagFromUrl(*href)) {
        // <updated> can change when notes are edited. Only <published>
        // is suitable for ordering a workflow build against a final release.
        size_t pos = 0;
        uint64_t published = 0;
        if (NextOpeningElement(entry, "published", pos)) {
          const auto close = entry.find("</published>", pos);
          if (close != entry.npos) published = PublicationTime(entry.substr(pos, close - pos));
        }
        tags.push_back({*tag, false, published});
        break;
      }
    }
    cursor = end + std::string_view("</entry>").size();
  }
  return tags;
}

inline bool MatchesGitHubPath(std::string_view href, std::string_view expected) {
  if (href.substr(0, kGitHubOrigin.size()) == kGitHubOrigin) href.remove_prefix(kGitHubOrigin.size());
  size_t position = 0;
  for (size_t i = 0; i < href.size(); ++i) {
    char ch = href[i];
    if (ch == '%' && i + 2 < href.size() && href[i + 1] == '2' &&
        (href[i + 2] == 'B' || href[i + 2] == 'b')) {
      ch = '+';
      i += 2;
    }
    if (position == expected.size() || ch != expected[position++]) return false;
  }
  return position == expected.size();
}

inline std::string ReleasesPath(int page) {
  if (page == 1) return kReleasesWebPath;
  return std::string(kReleasesWebPath) + "?page=" + std::to_string(page);
}

inline bool HasNextPage(std::string_view body, int page) {
  const auto next = ReleasesPath(page + 1);
  size_t cursor = 0;
  while (const auto link = NextOpeningElement(body, "a", cursor)) {
    if (QuotedAttribute(*link, "rel") != "next" &&
        QuotedAttribute(*link, "class") != "next_page") continue;
    const auto href = QuotedAttribute(*link, "href");
    if (href && MatchesGitHubPath(*href, next)) return true;
  }
  return false;
}

inline bool HasReleaseBadge(std::string_view header, std::string_view badge) {
  size_t cursor = 0;
  while (NextOpeningElement(header, "span", cursor)) {
    const auto label = header.substr(cursor, header.find('<', cursor) - cursor);
    const auto first = label.find_first_not_of(" \t\r\n");
    if (first == label.npos) continue;
    const auto last = label.find_last_not_of(" \t\r\n");
    if (label.substr(first, last - first + 1) == badge) return true;
  }
  return false;
}

// Only read a release's own header. Notes can link to other releases or
// contain text that looks like GitHub's prerelease badge.
inline bool ReadReleasePage(std::string_view body, Tags& tags) {
  size_t cursor = 0;
  bool recognized = false;
  while (tags.size() < kMaximumReleases) {
    const auto section = NextOpeningElement(body, "section", cursor);
    if (!section) break;
    auto id = QuotedAttribute(*section, "data-release-anchor");
    if (!id) id = QuotedAttribute(*section, "id");
    constexpr std::string_view prefix = "release-";
    if (!id || id->substr(0, prefix.size()) != prefix) continue;
    id->remove_prefix(prefix.size());
    const auto end = body.find("</section>", cursor);
    if (end == body.npos) return false;
    auto header = body.substr(cursor, end - cursor);
    cursor = end + std::string_view("</section>").size();
    header = header.substr(0, header.find("markdown-body"));
    size_t pos = 0;
    while (const auto link = NextOpeningElement(header, "a", pos)) {
      const auto href = QuotedAttribute(*link, "href");
      if (!href) continue;
      auto tag = ReleaseTagFromUrl(*href);
      if (!tag || *tag != *id) continue;
      recognized = true;
      if (!HasReleaseBadge(header, "Draft")) {
        size_t time_cursor = 0;
        const auto time = NextOpeningElement(header, "relative-time", time_cursor);
        const auto date = time ? QuotedAttribute(*time, "datetime") : std::nullopt;
        tags.push_back({*tag, HasReleaseBadge(header, "Pre-release"),
                        PublicationTime(date.value_or(""))});
      }
      break;
    }
  }
  return recognized;
}

}  // namespace crossdesk::updates::catalog
