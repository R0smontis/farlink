#include "release_check.h"
#include "update_session_recovery.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string_view>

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
    return 0;
  }
  CheckSelection();
  CheckAssetSelectionAndSecurity();
  CheckSessionRecoveryAndHostReconnect();
  return 0;
}
