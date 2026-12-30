#include "github_release_client.h"
#include "update_session_recovery.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace {

using crossdesk::updates::CheckError;
using crossdesk::updates::DefaultUpdateChannel;
using crossdesk::updates::ReleasePlatform;
using crossdesk::updates::SelectRelease;
using crossdesk::updates::UpdateAssetKind;
using crossdesk::updates::UpdateChannel;
using nlohmann::json;

constexpr std::string_view kReleasePage = "https://github.com/R0smontis/farlink/releases/tag/";
constexpr std::string_view kDownloadBase =
    "https://github.com/R0smontis/farlink/releases/download/";
constexpr UpdateChannel kChannels[] = {UpdateChannel::stable, UpdateChannel::beta};

json Release(std::string_view tag, bool prerelease = false, bool draft = false) {
  return {{"tag_name", tag}, {"prerelease", prerelease}, {"draft", draft},
          {"html_url", std::string(kReleasePage) + std::string(tag)}};
}

void Require(bool condition, const char* expectation) {
  if (!condition) {
    std::cerr << expectation << '\n';
    std::exit(1);
  }
}

void CheckSelection() {
  Require(DefaultUpdateChannel("1.7.7") == UpdateChannel::stable &&
              DefaultUpdateChannel("v1.7.7+local.012") == UpdateChannel::stable,
          "Stable versions, including build metadata, must default to the stable channel");
  Require(DefaultUpdateChannel("v1.7.7-beta.6+local.012") == UpdateChannel::beta &&
              DefaultUpdateChannel("1.7.7-rc.1") == UpdateChannel::beta,
          "Every valid prerelease version must default to the beta channel");

  const auto previews = json::array({Release("v1.8.1-pre.9.11", true),
      Release("v1.8.1-pre.10.1", true), Release("v1.8.1-pre.10.2", true)}).dump();
  Require(SelectRelease("1.8.1-pre.9.99+local", previews).tag == "v1.8.1-pre.10.2" &&
              SelectRelease("1.8.1-pre.10.1", previews).tag == "v1.8.1-pre.10.2" &&
              SelectRelease("1.8.1-pre.10.2+build", previews).tag.empty() &&
              SelectRelease("1.8.1-pre.9", previews, UpdateChannel::stable).tag.empty(),
          "Compare pre numbers and attempts numerically, ignoring build metadata and honoring stable");
  Require(SelectRelease("1.8.0-beta.8.pre.9.1", json::array({
              Release("v1.8.0-beta.8.pre.10.1", true)}).dump()).tag ==
              "v1.8.0-beta.8.pre.10.1",
          "An existing beta prefix must not hide a newer pre number");

  const auto betas = json::array({Release("v1.7.7-beta.9", true),
      Release("v1.7.7-beta.10", true), Release("v1.7.7-beta.6", true),
      Release("v1.7.7-beta.5", true)}).dump();
  const auto update = SelectRelease("1.7.7-beta.6", betas);
  Require(update.error == CheckError::none && update.tag == "v1.7.7-beta.10" &&
          update.release_url == std::string(kReleasePage) + "v1.7.7-beta.10",
          "Beta.10 must outrank beta.9 and beta.6 and carry its exact release page");
  Require(SelectRelease("1.7.7-beta.6", betas, UpdateChannel::beta).tag ==
              "v1.7.7-beta.10",
          "The explicit beta channel must select the highest newer beta");
  const auto same = SelectRelease("v1.7.7-beta.10+local.012", betas);
  Require(same.error == CheckError::none && same.tag.empty() && same.release_url.empty(),
          "Same version with build metadata must not be reported as a newer release");
  const auto stable = SelectRelease("1.7.6", betas);
  Require(stable.error == CheckError::none && stable.tag.empty(),
          "Stable installations must not see beta releases, even on a newer base version");
  Require(SelectRelease("1.7.6", betas, UpdateChannel::beta).tag ==
              "v1.7.7-beta.10",
          "Stable installations must see newer betas when explicitly opting in");
  Require(SelectRelease("1.7.7-beta.6", betas, UpdateChannel::stable).tag.empty(),
          "The explicit stable channel must reject betas even from a beta installation");
  Require(SelectRelease("1.7.7", betas, UpdateChannel::beta).tag.empty(),
          "Opting in to beta must not downgrade a stable version to an older prerelease");

  const auto mixed = json::array({Release("v2.10.0-beta.1"),
      Release("v2.9.0", true), Release("v2.11.0", false, true),
      Release("v2.12.0-beta.1", true, true),
      Release("v1.8.0"), Release("v2.1.1"), Release("v2.1.0")}).dump();
  Require(SelectRelease("v1.7.7", mixed).tag == "v2.1.1",
          "Stable builds must select the highest stable tag and reject flagged releases and drafts");
  Require(SelectRelease("v1.7.7", mixed, UpdateChannel::stable).tag == "v2.1.1",
          "The stable channel must reject both prerelease tags and GitHub prerelease flags");
  Require(SelectRelease("v1.7.7", mixed, UpdateChannel::beta).tag == "v2.10.0-beta.1",
          "The beta channel must accept prerelease tags regardless of the flag and ignore drafts");
  Require(SelectRelease("v1.7.7",
                        json::array({Release("v2.9.0", true)}).dump(),
                        UpdateChannel::beta).tag == "v2.9.0",
          "The beta channel must also accept stable tags marked as GitHub prereleases");
  Require(SelectRelease("v2.1.1-beta.9", json::array({Release("v2.1.1")}).dump()).tag == "v2.1.1",
          "The corresponding stable version replaces a beta");
  const auto replacements = json::array({Release("v2.1.1-beta.10", true),
                                         Release("v2.1.1")}).dump();
  const auto older = json::array({Release("v2.1.0"),
                                 Release("v2.1.1-beta.8", true)}).dump();
  for (const auto channel : kChannels) {
    Require(SelectRelease("v2.1.1-beta.9", replacements, channel).tag == "v2.1.1",
            "A stable release must replace its beta on either channel and outrank every same-base beta");
    Require(SelectRelease("v2.1.1-beta.9", older, channel).tag.empty(),
            "Neither channel may report an older stable release or beta as an update");
    Require(SelectRelease("v2.1.1+local.012", replacements, channel).tag.empty(),
            "Neither channel may report the same stable version or its betas as an update");
    Require(SelectRelease("v1.7.7-beta.10+local.012", betas, channel).tag.empty(),
            "Build metadata must not make the same beta a newer version on either channel");
  }

  auto unsafe_host = Release("v3.1.0");
  unsafe_host["html_url"] = "https://github.com.evil.example/R0smontis/farlink/releases/tag/v3.1.0";
  auto unsafe_path = Release("v3.2.0");
  unsafe_path["html_url"] = "https://github.com/R0smontis/farlink/releases/download/v3.2.0/installer.exe";
  auto wrong_tag = Release("v3.3.0");
  wrong_tag["html_url"] = std::string(kReleasePage) + "v3.2.0";
  auto encoded = Release("v1.8.0+build.1");
  encoded["html_url"] = std::string(kReleasePage) + "v1.8.0%2Bbuild.1";
  const auto malformed = json::array({unsafe_host, unsafe_path, wrong_tag,
      Release("v4.0.0-beta.01", true), Release("v4.00.0"), Release("v4.0.0+"),
      Release("v4.0.0/evil"), Release("v4.0.0-beta."),
      json{{"tag_name", "v4.0.0"}, {"draft", "false"}}, nullptr, encoded}).dump();
  const auto safe = SelectRelease("1.7.7-beta.6", malformed);
  Require(safe.tag == "v1.8.0+build.1" &&
          safe.release_url == encoded["html_url"].get_ref<const std::string&>(),
          "Unsafe URLs and malformed rows must not displace a valid release");
  Require(SelectRelease("1.7.7-beta.6", "{\"message\":\"unexpected\"}").error ==
              CheckError::invalid_response &&
          SelectRelease("1.7.7-beta.6", "[}").error == CheckError::invalid_response,
          "A response other than a valid GitHub releases array is an error");
  constexpr std::string_view invalid_versions[] = {
      "1.7.7.0", "1.7.7-beta.01", "1.07.7-beta.1", "v1.7.7+", ""};
  for (const auto current_version : invalid_versions) {
    Require(DefaultUpdateChannel(current_version) == UpdateChannel::stable &&
                SelectRelease(current_version, betas).error == CheckError::invalid_version,
            "Invalid versions must default to stable while still reporting an invalid-version error");
    for (const auto channel : kChannels) {
      Require(SelectRelease(current_version, betas, channel).error ==
                  CheckError::invalid_version,
              "An explicit channel must not hide an invalid current version");
    }
  }
}

void CheckAssetSelectionAndSecurity() {
  auto release = Release("v1.8.0");
  release["assets"] = json::array({
      {{"name", "farlink-macos-arm64-v1.8.0.dmg"},
       {"browser_download_url",
        std::string(kDownloadBase) + "v1.8.0/farlink-macos-arm64-v1.8.0.dmg"},
       {"size", 42000000}},
      {{"name", "SHA256SUMS.macos.txt"},
       {"browser_download_url",
        std::string(kDownloadBase) + "v1.8.0/SHA256SUMS.macos.txt"},
       {"size", 512}},
      {{"name", "farlink-windows-x64-v1.8.0-setup.exe"},
       {"browser_download_url",
        std::string(kDownloadBase) + "v1.8.0/farlink-windows-x64-v1.8.0-setup.exe"},
       {"size", 38000000}},
      {{"name", "farlink-windows-x64-v1.8.0-portable.zip"},
       {"browser_download_url",
        std::string(kDownloadBase) + "v1.8.0/farlink-windows-x64-v1.8.0-portable.zip"},
       {"size", 35000000}},
      {{"name", "SHA256SUMS.windows.txt"},
       {"browser_download_url",
        std::string(kDownloadBase) + "v1.8.0/SHA256SUMS.windows.txt"},
       {"size", 512}},
  });
  const std::string payload = json::array({release}).dump();

  const auto mac = SelectRelease(
      "1.7.7", payload, ReleasePlatform{ReleasePlatform::Os::macos, "arm64", false});
  Require(mac.HasVerifiedAsset() && mac.asset.kind == UpdateAssetKind::macos_dmg &&
              mac.asset.name == "farlink-macos-arm64-v1.8.0.dmg" &&
              mac.checksums_name == "SHA256SUMS.macos.txt" &&
              !mac.checksums_url.empty(),
          "macOS arm64 must pick the .dmg asset and SHA256SUMS.macos.txt");

  namespace fs = std::filesystem;
  const auto temp = fs::temp_directory_path() / ("farlink-install-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  const auto machine = temp / "Program Files";
  const auto user = temp / "LocalAppData";
  const auto portable = temp / "Portable";
  fs::create_directories(portable);
  const auto windows_release = [&](const fs::path& folder) {
    const bool installed = crossdesk::updates::IsWindowsSetupInstall(folder, machine, user);
    return SelectRelease("1.7.7", payload, ReleasePlatform{ReleasePlatform::Os::windows, "x64", !installed});
  };
  Require(windows_release(machine / "Farlink").asset.kind == UpdateAssetKind::windows_setup_exe,
          "A machine installation must be updated through Setup");
  const auto win_setup = windows_release(user / "Programs" / "Farlink");
  Require(win_setup.HasVerifiedAsset() &&
              win_setup.asset.kind == UpdateAssetKind::windows_setup_exe &&
              win_setup.asset.name == "farlink-windows-x64-v1.8.0-setup.exe" &&
              win_setup.checksums_name == "SHA256SUMS.windows.txt",
          "Windows setup build must pick setup.exe and SHA256SUMS.windows.txt");

  const auto win_portable = windows_release(portable);
  std::ofstream(portable / "unins000.exe").put('x');
  Require(windows_release(portable).asset.kind == UpdateAssetKind::windows_setup_exe,
          "An Inno uninstaller marks a custom install location even in a portable build");
  fs::remove_all(temp);
  Require(win_portable.HasVerifiedAsset() &&
              win_portable.asset.kind == UpdateAssetKind::windows_portable_zip &&
              win_portable.asset.name == "farlink-windows-x64-v1.8.0-portable.zip" &&
              win_portable.checksums_name == "SHA256SUMS.windows.txt",
          "Windows portable build must pick portable.zip and SHA256SUMS.windows.txt");

  Require(crossdesk::updates::IsTrustedDownloadUrl(
              "https://release-assets.githubusercontent.com/github-production-release-asset/123"),
          "GitHub release-assets CDN over HTTPS must be allowed");
  Require(!crossdesk::updates::IsTrustedDownloadUrl(
              "http://github.com/R0smontis/farlink/releases/download/v1.8.0/a.dmg"),
          "Plain HTTP download URLs must be rejected");
  Require(!crossdesk::updates::IsTrustedDownloadUrl(
              "https://evil.example/farlink-macos-arm64-v1.8.0.dmg"),
          "Untrusted download hosts must be rejected");

  const std::string sums =
      "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD  *farlink-macos-arm64-v1.8.0.dmg\n";
  const auto parsed =
      crossdesk::updates::ParseSha256Sums(sums, "farlink-macos-arm64-v1.8.0.dmg");
  Require(parsed &&
              *parsed ==
                  "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
          "ParseSha256Sums must normalize uppercase hex and leading binary marker");

  const auto tmp_file =
      std::filesystem::temp_directory_path() / "farlink_sha256_test_abc.bin";
  {
    std::ofstream out(tmp_file, std::ios::binary | std::ios::trunc);
    out.write("abc", 3);
  }
  const auto digest = crossdesk::updates::ComputeFileSha256(tmp_file);
  std::error_code ec;
  std::filesystem::remove(tmp_file, ec);
  Require(digest &&
              *digest ==
                  "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
          "ComputeFileSha256 must match NIST SHA-256 vector for 'abc'");

  // Published GitHub Releases merge platform checksums into a single SHA256SUMS file.
  json merged_release = Release("v1.8.0-beta.1", true);
  merged_release["assets"] = json::array({
      {{"name", "farlink-macos-arm64-1.8.0-beta.1.dmg"},
       {"browser_download_url",
        std::string(kDownloadBase) + "v1.8.0-beta.1/farlink-macos-arm64-1.8.0-beta.1.dmg"},
       {"size", 32000000}},
      {{"name", "farlink-windows-x64-1.8.0-beta.1-setup.exe"},
       {"browser_download_url",
        std::string(kDownloadBase) + "v1.8.0-beta.1/farlink-windows-x64-1.8.0-beta.1-setup.exe"},
       {"size", 42000000}},
      {{"name", "farlink-windows-x64-1.8.0-beta.1-portable.zip"},
       {"browser_download_url",
        std::string(kDownloadBase) + "v1.8.0-beta.1/farlink-windows-x64-1.8.0-beta.1-portable.zip"},
       {"size", 38000000}},
      {{"name", "SHA256SUMS"},
       {"browser_download_url",
        std::string(kDownloadBase) + "v1.8.0-beta.1/SHA256SUMS"},
       {"size", 512}},
  });
  const std::string merged_payload = json::array({merged_release}).dump();
  const auto mac_beta = SelectRelease(
      "1.7.7-beta.7", merged_payload, ReleasePlatform{ReleasePlatform::Os::macos, "arm64", false});
  Require(mac_beta.HasVerifiedAsset() &&
              mac_beta.asset.name == "farlink-macos-arm64-1.8.0-beta.1.dmg" &&
              mac_beta.checksums_name == "SHA256SUMS",
          "macOS beta check must accept combined SHA256SUMS on published releases");
  const auto win_beta = SelectRelease(
      "1.7.7-beta.7", merged_payload, ReleasePlatform{ReleasePlatform::Os::windows, "x64", false});
  Require(win_beta.HasVerifiedAsset() &&
              win_beta.asset.name == "farlink-windows-x64-1.8.0-beta.1-setup.exe" &&
              win_beta.checksums_name == "SHA256SUMS",
          "Windows beta check must accept combined SHA256SUMS on published releases");

  struct PlatformAssets {
    ReleasePlatform platform;
    UpdateAssetKind kind;
    std::string_view stable_name;
    std::string_view beta_name;
    std::string_view checksums_name;
  };
  const PlatformAssets platform_assets[] = {
      {{ReleasePlatform::Os::macos, "arm64", false}, UpdateAssetKind::macos_dmg,
       "farlink-macos-arm64-v1.8.0.dmg", "farlink-macos-arm64-1.8.0-beta.1.dmg",
       "SHA256SUMS.macos.txt"},
      {{ReleasePlatform::Os::windows, "x64", false}, UpdateAssetKind::windows_setup_exe,
       "farlink-windows-x64-v1.8.0-setup.exe", "farlink-windows-x64-1.8.0-beta.1-setup.exe",
       "SHA256SUMS.windows.txt"},
      {{ReleasePlatform::Os::windows, "x64", true}, UpdateAssetKind::windows_portable_zip,
       "farlink-windows-x64-v1.8.0-portable.zip", "farlink-windows-x64-1.8.0-beta.1-portable.zip",
       "SHA256SUMS.windows.txt"},
  };
  for (const auto& expected : platform_assets) {
    for (const auto channel : kChannels) {
      const auto stable_asset = SelectRelease(
          "1.7.7-beta.7", payload, channel, expected.platform);
      Require(stable_asset.error == CheckError::none && stable_asset.tag == "v1.8.0" &&
                  stable_asset.HasVerifiedAsset() && stable_asset.asset.kind == expected.kind &&
                  stable_asset.asset.name == expected.stable_name &&
                  stable_asset.asset.download_url ==
                      std::string(kDownloadBase) + "v1.8.0/" + std::string(expected.stable_name) &&
                  stable_asset.checksums_name == expected.checksums_name &&
                  stable_asset.checksums_url ==
                      std::string(kDownloadBase) + "v1.8.0/" + std::string(expected.checksums_name),
              "Both channels must preserve the exact platform asset and checksum URLs for stable releases");

      const auto beta_asset = SelectRelease(
          "1.7.7", merged_payload, channel, expected.platform);
      if (channel == UpdateChannel::stable) {
        Require(beta_asset.error == CheckError::none && beta_asset.tag.empty() &&
                    beta_asset.release_url.empty() && !beta_asset.HasVerifiedAsset() &&
                    beta_asset.asset.kind == UpdateAssetKind::none &&
                    beta_asset.asset.name.empty() && beta_asset.asset.download_url.empty() &&
                    beta_asset.checksums_url.empty(),
                "The stable channel must not expose assets from an ineligible beta release");
      } else {
        Require(beta_asset.error == CheckError::none && beta_asset.tag == "v1.8.0-beta.1" &&
                    beta_asset.HasVerifiedAsset() && beta_asset.asset.kind == expected.kind &&
                    beta_asset.asset.name == expected.beta_name &&
                    beta_asset.asset.download_url ==
                        std::string(kDownloadBase) + "v1.8.0-beta.1/" + std::string(expected.beta_name) &&
                    beta_asset.checksums_name == "SHA256SUMS" &&
                    beta_asset.checksums_url ==
                        std::string(kDownloadBase) + "v1.8.0-beta.1/SHA256SUMS",
                "An explicit beta opt-in must select verified macOS, Windows setup, and portable assets");
      }
    }
  }
}

using namespace crossdesk::updates::detail;
using Kind = ReleaseDocumentKind;
const std::string kList = "/R0smontis/farlink/releases";
const std::string kAssets = kList + "/expanded_assets/";
const std::string kApi = "/repos/R0smontis/farlink/releases?per_page=100";
const ReleasePlatform kMac{ReleasePlatform::Os::macos, "arm64", false};

std::string Section(const std::string& tag, const std::string& badge = "",
                    const std::string& published = "") {
  return "<section data-release-anchor='release-" + tag + "'><a href='" + kList +
         "/tag/" + tag + "'>Farlink</a><span class='Label'> " + badge +
         " </span><relative-time datetime='" + published + "'></relative-time>"
         "<div class='markdown-body'><span>Pre-release</span></div>"
         "<include-fragment loading='lazy' src='https://github.com" +
         kAssets + tag + "'></include-fragment></section>";
}

std::string AssetLink(const std::string& tag, const std::string& name) {
  return "<a href='" + kList + "/download/" + tag + "/" + name + "'>download</a>";
}

struct Response {
  Kind kind;
  std::string path;
  int status;
  std::string body;
  std::string location = {};
  CheckError error = CheckError::none;
};

crossdesk::updates::CheckResult Replay(
    std::string_view current, UpdateChannel channel, const ReleasePlatform& platform,
    const std::vector<Response>& responses,
    Deadline deadline = std::chrono::steady_clock::now() + crossdesk::updates::kCheckDeadline) {
  size_t index = 0;
  auto result = CheckGitHubReleases(current, channel, platform, deadline,
      [&](Kind kind, const std::string& path, Deadline until) {
        Require(index < responses.size(), "Unexpected request after replay ended");
        const auto& expected = responses[index++];
        Require(kind == expected.kind && path == expected.path, "Wrong endpoint or request order");
        Require(until <= deadline && until <= std::chrono::steady_clock::now() + std::chrono::seconds(2),
                "Each endpoint must respect both the check deadline and its request budget");
        ReleaseDocument doc;
        doc.result.error = expected.error;
        doc.result.http_status = expected.status;
        doc.body = expected.body;
        doc.location = expected.location;
        return doc;
      });
  Require(index == responses.size(), "Expected more requests during replay");
  return result;
}

void CheckPublicationOrder() {
  const std::string early = "v1.8.1-pre.34.1", stable = "v1.8.1";
  const std::string previous = "v1.8.1-pre.72.1", latest = "v1.8.1-pre.74.1";
  const std::string t34 = "2026-12-16T14:41:43Z", final_time = "2026-12-18T02:16:55Z";
  const std::string t72 = "2026-12-27T18:22:22Z", t74 = "2026-12-27T19:56:53Z";
  const auto published = [](const std::string& tag, const std::string& time) {
    auto release = Release(tag, tag.find('-') != tag.npos);
    release["published_at"] = time;
    for (const auto& name : {"farlink-macos-arm64-" + tag.substr(1) + ".dmg", std::string("SHA256SUMS")})
      release["assets"].push_back({{"name", name},
          {"browser_download_url", std::string(kDownloadBase) + tag + "/" + name}});
    return release;
  };
  const auto beta = UpdateChannel::beta;
  const auto history = json::array({published(stable, final_time), published(early, t34),
                                    published(latest, t74), published(previous, t72)});
  const auto payload = history.dump();
  const auto local = "1.8.1-pre.72.1+local";
  const auto update = SelectRelease(local, payload, kMac);
  Require(update.tag == latest && update.IsUpdateFor(local) && !update.IsUpdateFor(latest) &&
              update.HasVerifiedAsset(), "pre72 must upgrade to pre74, not the older final");
  const std::atomic<bool> cancelled{true};
  const auto stale = crossdesk::updates::DownloadVerifiedRelease(
      latest, update, {}, cancelled, {});
  Require(stale.error == crossdesk::updates::DownloadError::invalid_url,
          "A check performed for another installed version must fail before downloading");
  auto next_base = history;
  next_base.push_back(published("v1.8.2-pre.75.1", "2026-12-28T04:30:00Z"));
  Require(SelectRelease(latest, next_base.dump(), kMac).tag == "v1.8.2-pre.75.1" &&
              SelectRelease(stable, next_base.dump(), kMac).tag.empty(),
          "A new base can reach legacy pre builds without opting stable users into previews");
  Require(SelectRelease(latest, payload, kMac).tag.empty() &&
              SelectRelease(previous, payload, UpdateChannel::stable, kMac).tag.empty(),
          "A final published before the installed workflow run cannot replace it");
  Require(SelectRelease(early, payload, UpdateChannel::stable, kMac).tag == stable &&
              SelectRelease(early, payload, kMac).tag == latest &&
              SelectRelease("1.8.0", payload, beta, kMac).tag == latest &&
              SelectRelease(stable, payload, beta, kMac).tag == latest &&
              SelectRelease(stable, payload, kMac).tag.empty(),
          "Publish order must work from both sides of a final without leaking beta to stable");
  auto partial = history;
  partial[2]["assets"] = json::array();
  Require(SelectRelease(previous, partial.dump(), kMac).tag == latest &&
              !SelectRelease(previous, partial.dump(), kMac).HasVerifiedAsset(),
          "A missing package must not fall back to an old verified final");
  for (const auto& date : {"", "2026-02-30T00:00:00Z", "2026-12-27T18:22:22Z"}) {
    const auto unknown = json::array({published(stable, date), published(previous, t72)}).dump();
    Require(SelectRelease(previous, unknown, kMac).tag.empty(),
            "Missing, invalid and identical dates cannot prove an upgrade");
  }
  Require(SelectRelease("1.8.1-pre.73.1", json::array({published(stable, final_time)}).dump()).tag.empty(),
          "An unpublished installed run cannot be downgraded by a same-base final");
  Require(SelectRelease(latest, json::array({published(previous, "2027-01-01T00:00:00Z"),
              published("v1.8.0", "2027-01-02T00:00:00Z")}).dump()).tag.empty(),
          "Republishing a lower version later does not upgrade it");
  const auto page = Section(stable, "Latest", final_time) + Section(latest, "Pre-release", t74) +
                    Section(previous, "Pre-release", t72) + Section(early, "Pre-release", t34);
  const auto links = AssetLink(latest, "farlink-macos-arm64-1.8.1-pre.74.1.dmg") +
                     AssetLink(latest, "SHA256SUMS");
  const auto web = Replay(local, beta, kMac, {{Kind::releases, kList, 200, page},
      {Kind::assets, kAssets + latest, 200, links}});
  Require(web.tag == latest && web.IsUpdateFor(local) && web.HasVerifiedAsset() &&
              Replay(latest, beta, kMac, {{Kind::releases, kList, 200, page}}).tag.empty(),
          "The public HTML page must select the same update without an API request");
  const auto fallback = Replay(latest, UpdateChannel::stable, kMac, {
      {Kind::releases, kList, 503, ""},
      {Kind::latest, kList + "/latest", 302, "", kList + "/tag/" + stable},
      {Kind::api, kApi, 200, payload}});
  Require(fallback.tag.empty(), "A latest redirect is not publication evidence");
  const auto newer_final = published(stable, "2026-12-28T04:00:00Z");
  const auto promoted = Replay(latest, beta, kMac, {
      {Kind::releases, kList, 200, Section(stable) + Section(latest)},
      {Kind::api, kApi, 200, json::array({newer_final, published(latest, t74)}).dump()}});
  Require(promoted.tag == stable && promoted.IsUpdateFor(latest),
          "A confirmed later final must remain installable when HTML timestamps are missing");
  const auto edited = Replay(latest, beta, kMac, {
      {Kind::releases, kList, 503, ""},
      {Kind::atom, kList + ".atom", 200, "<feed xmlns='http://www.w3.org/2005/Atom'>"
       "<entry><link rel='alternate' href='" + kList + "/tag/" + stable + "'/>"
       "<updated>2027-01-01T00:00:00Z</updated></entry></feed>"},
      {Kind::api, kApi, 200, payload}});
  Require(edited.tag.empty(), "Editing old release notes must never promote an older final");
}

void CheckWebReleases() {
  const auto beta = UpdateChannel::beta;
  const auto stable = UpdateChannel::stable;
  const std::string next = "<a rel='next' href='" + kList + "?page=2'>Next</a>";
  const std::string tag = "v1.8.1-pre.10";
  const std::string name = "farlink-macos-arm64-1.8.1-pre.10.dmg";
  const auto mac = AssetLink(tag, name) + AssetLink(tag, "SHA256SUMS") +
                   AssetLink(tag, "SHA256SUMS.macos.txt");
  const auto page = Section("v1.8.1-pre.9") + next;
  const auto update = Replay("1.8.1-pre.9", beta, kMac, {
      {Kind::releases, kList, 200, page},
      {Kind::releases, kList + "?page=2", 200, Section(tag) + Section("v9.0.0", "Draft")},
      {Kind::assets, kAssets + tag, 200, mac}});
  Require(update.HasVerifiedAsset() && update.tag == tag && update.asset.name == name &&
              update.checksums_name == "SHA256SUMS.macos.txt" &&
              update.asset.download_url == std::string(kDownloadBase) + tag + "/" + name,
          "The second page can contain a higher pre number, with no API request");
  const auto partial = Replay("1.8.1-pre.9", beta, kMac, {
      {Kind::releases, kList, 200, Section(tag) + next},
      {Kind::releases, kList + "?page=2", 502, Section("v9.0.0")},
      {Kind::assets, kAssets + tag, 200, mac}});
  Require(partial.tag == tag && partial.HasVerifiedAsset(),
          "Failure on a later page must not discard an earlier valid release");
  std::vector<Response> limited;
  for (int page_number = 1; page_number <= 4; ++page_number) {
    const auto path = page_number == 1 ? kList : kList + "?page=" + std::to_string(page_number);
    limited.push_back({Kind::releases, path, 200,
        Section("v1.8." + std::to_string(page_number)) + Section("v1.7.9") +
        "<a rel='next' href='" + kList + "?page=" + std::to_string(page_number + 1) + "'>Next</a>"});
  }
  for (int number = 4; number > 0; --number) {
    const std::string version = "v1.8." + std::to_string(number);
    limited.push_back({Kind::assets, kAssets + version, 200,
                       AssetLink(version, "farlink-macos-arm64-" + version + ".dmg")});
  }
  limited.push_back({Kind::api, kApi, 503, ""});
  const auto manual = Replay("1.7.8", stable, kMac, limited);
  Require(manual.tag == "v1.8.4" && !manual.HasVerifiedAsset() && manual.checksums_url.empty(),
          "Bound pagination and keep only the manual link if all packages lack checksums");
  const auto filtered = Section(tag) + Section("v1.8.2", "Pre-release") +
      "<!--" + Section("v5.0.0") + "--><script>" + Section("v6.0.0") + "</script>" +
      "<a rel='next' href='https://evil.example" + kList + "?page=2'>Next</a>";
  const auto current = Replay("1.8.1-pre.9", stable, kMac, {{Kind::releases, kList, 200, filtered}});
  Require(current.error == CheckError::none && current.tag.empty(),
          "Stable must skip GitHub flags and prerelease tags, and reject external pagination");
  const auto flagged = Replay("1.8.1-pre.9", stable, kMac, {
      {Kind::releases, kList, 200, filtered + Section("v1.8.1-pre.9", "Pre-release", "2026-12-01T01:00:00Z") + next},
      {Kind::releases, kList + "?page=2", 200, Section("v1.8.1", "", "2026-12-18T01:00:00Z")},
      {Kind::assets, kAssets + "v1.8.1", 200, AssetLink("v1.8.1", "SHA256SUMS") +
          AssetLink("v1.8.1", "farlink-macos-arm64-v1.8.1.dmg")}});
  Require(flagged.tag == "v1.8.1" && flagged.HasVerifiedAsset(),
          "Explicit stable on pre must find the real stable release past prereleases");

  const auto setup = AssetLink(tag, "farlink-windows-x64-1.8.1-pre.10-setup.exe");
  const auto portable = AssetLink(tag, "farlink-windows-x64-1.8.1-pre.10-portable.zip");
  for (bool is_portable : {false, true}) {
    const auto windows = Replay("1.8.1-pre.9", beta,
        {ReleasePlatform::Os::windows, "x64", is_portable}, {
        {Kind::releases, kList, 200, Section("v1.8.2") + Section(tag)},
        {Kind::assets, kAssets + "v1.8.2", 200, AssetLink("v1.8.2", "SHA256SUMS") +
            AssetLink("v1.8.2", "farlink-windows-arm64-1.8.2-setup.exe")},
        {Kind::assets, kAssets + tag, 200, setup + portable + AssetLink(tag, "SHA256SUMS")}});
    Require(windows.tag == tag && windows.HasVerifiedAsset() &&
                windows.asset.kind == (is_portable ? UpdateAssetKind::windows_portable_zip
                                                   : UpdateAssetKind::windows_setup_exe),
            "A newer release for a different architecture must not hide a usable Windows package");
  }
  const auto unsafe = Replay("1.8.1-pre.9", beta, kMac, {
      {Kind::releases, kList, 200, Section(tag)},
      {Kind::assets, kAssets + tag, 200, "<!--" + mac + "--><script>" + mac + "</script>" +
          AssetLink("v1.8.1-pre.11", name) + AssetLink(tag, name + "?spoof") +
          "<a href='https://evil.example" + kList + "/download/" + tag + "/" + name +
          "'></a>" + AssetLink(tag, "SHA256SUMS")},
      {Kind::api, kApi, 0, "", "", CheckError::timeout}});
  Require(unsafe.tag == tag && !unsafe.HasVerifiedAsset() && unsafe.asset.download_url.empty(),
          "Spoofed links must only leave a manual release page when the API times out");

  const auto atom = Replay("1.8.1-pre.9", beta, kMac, {
      {Kind::releases, kList, 503, Section("v9.0.0")},
      {Kind::atom, kList + ".atom", 200, "<feed xmlns='http://www.w3.org/2005/Atom'>"
          "<entry><link rel='alternate' href='" + std::string(kReleasePage) + tag + "'/></entry></feed>"},
      {Kind::assets, kAssets + tag, 200, mac}});
  Require(atom.tag == tag && atom.HasVerifiedAsset(), "A non-200 list must fall back to Atom on beta");
  const auto latest = Replay("1.8.0", stable, kMac, {
      {Kind::releases, kList, 200, "<html>Sign in</html>"},
      {Kind::latest, kList + "/latest", 302, "", kList + "/tag/v1.8.1"},
      {Kind::assets, kAssets + "v1.8.1", 200, AssetLink("v1.8.1", "SHA256SUMS") +
          AssetLink("v1.8.1", "farlink-macos-arm64-1.8.1.dmg")}});
  Require(latest.tag == "v1.8.1" && latest.HasVerifiedAsset(),
          "Stable can use a validated latest redirect when the releases page is malformed");

  auto good = Release(tag, true);
  for (const auto& file : {name, std::string("SHA256SUMS")}) {
    good["assets"].push_back({{"name", file},
        {"browser_download_url", std::string(kDownloadBase) + tag + "/" + file}});
  }
  auto wrong = Release("v1.8.2");
  for (const auto& file : {name, std::string("SHA256SUMS")}) {
    wrong["assets"].push_back({{"name", file},
        {"browser_download_url", std::string(kDownloadBase) + "v1.8.2/" + file}});
  }
  const auto api = Replay("1.8.1-pre.9", beta, kMac, {
      {Kind::releases, kList, 200, Section(tag)},
      {Kind::assets, kAssets + tag, 404, mac},
      {Kind::api, kApi, 200, json::array({wrong, good}).dump()}});
  Require(api.tag == tag && api.HasVerifiedAsset(),
          "Ignore non-200 assets and prefer a verified API package matching its release tag");
  const auto failed = Replay("1.8.0", stable, kMac, {
      {Kind::releases, kList, 0, "", "", CheckError::timeout},
      {Kind::latest, kList + "/latest", 302, "", "https://evil.example" + kList + "/tag/v5.0.0"},
      {Kind::api, kApi, 429, "[]"}});
  Require(failed.error == CheckError::rate_limited && failed.http_status == 429,
          "An unsafe redirect and failed API must not report up to date");
  Require(Replay("bad", stable, kMac, {}).error == CheckError::invalid_version &&
              Replay("1.8.0", stable, kMac, {}, std::chrono::steady_clock::now()).error ==
                  CheckError::timeout,
          "Invalid versions and expired checks must not make requests");
}

void CheckSessionRecoveryAndHostReconnect() {
  using namespace crossdesk::updates;
  const auto manifest_dir =
      std::filesystem::temp_directory_path() / "farlink_recovery_manifest_test";
  const auto manifest_path = manifest_dir / "manifest.json";
  std::error_code ec;
  std::filesystem::remove_all(manifest_dir, ec);
  RecoveryManifest manifest;
  manifest.created_epoch_sec = 1'700'000'000;
  manifest.target_version = "v1.8.0";
  manifest.sessions.push_back({false, "123456789", {}, 0, {}, true, false});
  manifest.sessions.push_back({true, "lan/192.168.1.10:21118", "192.168.1.10",
                               21118, "dev-abc", false, true});
  Require(SaveRecoveryManifest(manifest_path, manifest),
          "SaveRecoveryManifest must succeed");

  const auto loaded = ConsumeRecoveryManifest(manifest_path, 1'700'000'050);
  Require(loaded && loaded->sessions.size() == 2 &&
              loaded->sessions[0].remote_id == "123456789" &&
              loaded->sessions[1].is_lan &&
              loaded->sessions[1].lan_port == 21118 &&
              loaded->sessions[1].watch_only,
          "ConsumeRecoveryManifest must restore cloud and LAN session metadata");
  Require(!std::filesystem::exists(manifest_path),
          "ConsumeRecoveryManifest must delete the manifest after one-shot read");

  // Expired manifest (>180s TTL) must be rejected and removed.
  Require(SaveRecoveryManifest(manifest_path, manifest),
          "SaveRecoveryManifest must succeed for TTL check");
  Require(!ConsumeRecoveryManifest(manifest_path, 1'700'000'250).has_value() &&
              !std::filesystem::exists(manifest_path),
          "Expired recovery manifests must be discarded and deleted");
  std::filesystem::remove_all(manifest_dir, ec);

  // Host restart notice wire serialization & bounds clamping.
  const auto notice_wire = BuildHostRestartingMessage(4000, 90000);
  const auto parsed_notice = ParseHostRestartingMessage(notice_wire);
  Require(parsed_notice && parsed_notice->reason == "update" &&
              parsed_notice->retry_after_ms == 4000 &&
              parsed_notice->window_ms == 90000,
          "Host restart notice must round-trip cleanly");

  Require(!ParseHostRestartingMessage(R"({"type":"host_restarting"})") &&
              !ParseHostRestartingMessage(R"({"type":"host_restarting","reason":"shutdown"})") &&
              !ParseHostRestartingMessage(R"({"type":"host_disconnect","reason":"update"})"),
          "Only an explicit update notice can authorize update recovery");
  // HostReconnectScheduler backoff, cancel, and expiry.
  HostReconnectScheduler scheduler;
  const auto t0 = HostReconnectScheduler::Clock::now();
  scheduler.Schedule(manifest.sessions[0], "", *parsed_notice, t0);
  Require(scheduler.Size() == 1 && scheduler.PollDue(t0 + std::chrono::seconds(2)).empty(),
          "Reconnect must wait until retry_after_ms elapses");
  const auto first = scheduler.PollDue(t0 + std::chrono::seconds(4));
  Require(first.size() == 1 && first[0].attempts == 1,
          "First reconnect attempt fires after retry_after_ms");
  scheduler.Cancel("123456789");
  Require(scheduler.Size() == 0,
          "Cancel must stop scheduled reconnects after user disconnect or reconnect");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 3 && std::string_view(argv[1]) == "--live") {
    const auto result = crossdesk::updates::CheckForUpdate(argv[2]);
    if (result.error != CheckError::none) {
      std::cerr << "Check error " << static_cast<int>(result.error)
                << ", HTTP status " << result.http_status << '\n';
      return 1;
    }
    if (result.tag.empty()) std::cout << "Up to date\n";
    else std::cout << result.tag << '\n' << result.release_url << '\n';
    if (result.HasVerifiedAsset()) std::cout << result.asset.name << ' ' << result.checksums_name << '\n';
    return 0;
  }
  CheckSelection();
  CheckPublicationOrder();
  CheckWebReleases();
  CheckAssetSelectionAndSecurity();
  CheckSessionRecoveryAndHostReconnect();
  return 0;
}
