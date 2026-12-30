#include "config_center.h"
#include "common/filesystem_utf8.h"
#include "gui/features/gallery/gallery_stream_settings.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <nlohmann/json.hpp>
#include <random>
#include <stdexcept>
#include <settings_sync_wire.h>
#include <string>

namespace {
namespace fs = std::filesystem;
using crossdesk::ConfigCenter;
using Json = nlohmann::json;

const std::string kDevice = R"(["signal","private.invalid",9099,"174265389"])";
const std::string kLegacyId = "714592683";
const std::string kNativeMonitor = "vendor-monitor:8127";

void Expect(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

void Write(const fs::path& path, const std::string& bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << bytes;
  Expect(out.good(), "could not write fixture");
}

std::string Read(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  Expect(input.good(), "could not read fixture");
  return {std::istreambuf_iterator<char>(input), {}};
}

struct TempDirectory {
  fs::path path = fs::temp_directory_path() / ("farlink-preferences-test-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  TempDirectory() { fs::create_directories(path); }
  ~TempDirectory() {
    std::error_code error;
    fs::remove_all(path, error);
  }
};

void TestLocalDesktopPreferences(const fs::path& dir) {
  fs::create_directories(dir);
  const auto path = (dir / "config.ini").string();
  const auto damaged = dir / "broken-proxy.ini";
  Write(damaged, "[Settings]\nnetwork_proxy_mode=2\nnetwork_proxy_host=user@private\nnetwork_proxy_port=80\n");
  ConfigCenter broken(damaged.string());
  const auto invalid = broken.GetNetworkProxy();
  Expect(invalid.mode == ConfigCenter::NetworkProxy::Mode::http && !invalid.IsValid() && invalid.host.empty(),
         "an unusable explicit proxy must block the route without exposing its invalid content");
  Expect(broken.SetNetworkProxy({}) == 0 && ConfigCenter(damaged.string()).GetNetworkProxy().IsValid(),
         "an unusable saved endpoint must be repairable");
  ConfigCenter writer(path);
  using crossdesk::RemotePreviewMode;
  Expect(writer.GetRemotePreviewMode() == RemotePreviewMode::Wallpaper &&
         writer.SetRemotePreviewSettings(true, "screenshot") == 0 &&
         ConfigCenter(path).GetRemotePreviewMode() == RemotePreviewMode::Screenshot &&
         writer.SetRemotePreviewSettings(false, "screenshot") == 0 &&
         ConfigCenter(path).GetRemotePreviewMode() == RemotePreviewMode::Disabled &&
         writer.SetRemotePreviewSettings(true, "unsupported") != 0 &&
         writer.GetRemotePreviewMode() == RemotePreviewMode::Disabled &&
         writer.SetRemotePreviewSettings(true, "wallpaper") == 0 &&
         ConfigCenter(path).GetRemotePreviewMode() == RemotePreviewMode::Wallpaper,
         "preview source must be explicit, persistent and gated by the save toggle");
  auto frontend = writer.GetFrontendPreferences();
  Expect(!frontend.open_at_login && !frontend.clipboard_assist_detect,
         "new profiles must require a choice for login registration and clipboard recognition");
  std::string portable, error;
  Expect(writer.IsRemoteAssistAllowed() && writer.IsVideoTrueColor444() &&
         writer.ExportPortablePreferences(portable, error) &&
         !Json::parse(portable).at("preferences").contains("flutter_remote_assist_allowed") &&
         writer.SetRemoteAssistAllowed(false) == 0 && writer.ImportPortablePreferences(portable, error) &&
         !writer.IsRemoteAssistAllowed() && !ConfigCenter(path).IsRemoteAssistAllowed(),
         "portable preferences must not reopen assistance on a host that opted out");
  frontend.theme_mode = "dark";
  frontend.accent_color = "glacierBlue";
  frontend.capture_prevent_sleep = false;
  frontend.drag_drop_prompt = false;
  frontend.clipboard_assist_detect = true;
  const ConfigCenter::NetworkProxy proxy{ConfigCenter::NetworkProxy::Mode::socks5, "[::1]", 1081};
  const std::vector<ConfigCenter::BitrateTierConfig> tiers{{"Auto", 0}, {"Studio", 320}};
  const bool overlay = !writer.ShowNetworkOverlay();
  Expect(writer.SetFrontendPreferences(frontend) == 0 && writer.SetNetworkProxy(proxy) == 0 &&
         writer.SetBitrateTiers(tiers) == 0 && writer.SetShowNetworkOverlay(overlay) == 0 &&
         writer.SetAutomaticUpdateChecks(false) == 0, "saving desktop preferences failed");
  ConfigCenter reopened(path);
  Expect(reopened.GetFrontendPreferences() == frontend && reopened.GetNetworkProxy() == proxy &&
         reopened.GetBitrateTiers() == tiers && reopened.ShowNetworkOverlay() == overlay &&
         !reopened.AutomaticUpdateChecks(), "desktop preferences must survive reopening the profile");
  const auto before = Read(path);
  Expect(writer.SetNetworkProxy({ConfigCenter::NetworkProxy::Mode::http, "proxy.test:8080", 81}) != 0 &&
         writer.SetNetworkProxy({ConfigCenter::NetworkProxy::Mode::http, "proxy.test", 65536}) != 0 &&
         writer.SetBitrateTiers({{"Auto", 0}, {"Invalid", 501}}) != 0 && Read(path) == before,
         "invalid endpoints or caps must leave the entire profile unchanged");
  fs::rename(dir, dir.string() + "-moved");
  Write(dir, "not a directory");
  auto changed = frontend;
  changed.theme_mode = "system";
  Expect(writer.SetFrontendPreferences(changed) != 0 && writer.GetFrontendPreferences() == frontend &&
         writer.SetNetworkProxy({}) != 0 && writer.GetNetworkProxy() == proxy &&
         writer.SetBitrateTiers({{"Auto", 0}}) != 0 && writer.GetBitrateTiers() == tiers &&
         writer.SetShowNetworkOverlay(!overlay) != 0 && writer.ShowNetworkOverlay() == overlay &&
         writer.SetAutomaticUpdateChecks(true) != 0 && !writer.AutomaticUpdateChecks(),
         "failed writes changed a live desktop preference");
}

void TestInitialSignalingBinding(const fs::path& dir) {
  fs::create_directories(dir);
  const auto path = dir / "config.ini";
  ConfigCenter fresh(path.string());
  Expect(fresh.BindInitialServerEndpoint("example.test:9443", 443) != 0 &&
         !fresh.IsSelfHosted() && fresh.GetSignalServerHost().empty(),
         "normalized binding rejects an embedded port without partial writes");
  Expect(fresh.BindInitialServerEndpoint("example.test/proxy/rtc", 9443) == 0,
         "first-use binding failed");
  ConfigCenter reopened(path.string());
  Expect(reopened.IsSelfHosted() && reopened.GetSignalServerHost() == "example.test/proxy/rtc" &&
         reopened.GetSignalServerPort() == 9443, "first-use binding was not saved in full");
  const auto before = Read(path);
  Expect(reopened.BindInitialServerEndpoint("other.test", 443) != 0 && Read(path) == before,
         "initial binding must not replace saved settings");
  Expect(reopened.SetSelfHosted(false) == 0 &&
         reopened.BindInitialServerEndpoint("other.test", 443) != 0 &&
         reopened.SetServerEndpoint("wss://manual.test:1234/other", 443) == 0 &&
         reopened.SetSelfHosted(true) == 0 && reopened.GetSignalServerPort() == 1234,
         "disabled existing profiles must use the unchanged manual settings path");
  const auto blocked = dir / "blocked";
  fs::create_directories(blocked);
  ConfigCenter cannot_write((blocked / "config.ini").string());
  fs::rename(blocked, dir / "moved");
  Write(blocked, "not a directory");
  Expect(cannot_write.BindInitialServerEndpoint("example.test", 443) != 0 &&
         !cannot_write.IsSelfHosted() && cannot_write.GetSignalServerHost().empty() &&
         cannot_write.GetSignalServerPort() == 0, "failed save altered in-memory settings");
}

void TestHeadlessVirtualDisplay(const fs::path& dir) {
  fs::create_directories(dir);
  const auto path = dir / "config.ini";
  ConfigCenter fresh(path.string());
  Expect(!fresh.HeadlessVirtualDisplay(), "new host must not create virtual displays by default");
  Write(path, "[Settings]\nheadless_virtual_display=truthy\n");
  ConfigCenter host(path.string());
  Expect(!host.HeadlessVirtualDisplay(), "invalid config opted into display creation");
  Expect(host.SetHeadlessVirtualDisplay(true) == 0 && ConfigCenter(path.string()).HeadlessVirtualDisplay(),
         "explicit local headless policy was not persisted");
  std::string portable, error;
  Expect(host.ExportPortablePreferences(portable, error) &&
         !Json::parse(portable).at("preferences").contains("headless_virtual_display") &&
         host.SetHeadlessVirtualDisplay(false) == 0 &&
         host.ImportPortablePreferences(portable, error) && !host.HeadlessVirtualDisplay(),
         "importing another host's settings must not enable provisioning");
  fs::rename(dir, dir.string() + "-moved");
  Write(dir, "not a directory");
  Expect(host.SetHeadlessVirtualDisplay(true) != 0 && !host.HeadlessVirtualDisplay(),
         "failed config save enabled headless provisioning");
}

void TestProxyRouteHandoff(const fs::path& dir) {
  fs::create_directories(dir);
  ConfigCenter gui((dir / "gui.ini").string());
  const auto service = dir / "machine.ini";
  using Proxy = ConfigCenter::NetworkProxy;
  for (const Proxy& proxy : {Proxy{}, Proxy{Proxy::Mode::system, {}, 0},
          Proxy{Proxy::Mode::http, "local-proxy.example", 8118},
          Proxy{Proxy::Mode::socks5, "local-proxy.example", 1080}, Proxy{}}) {
    Expect(gui.SetNetworkProxy(proxy) == 0, "could not change network route");
    const auto shared = gui.ExportSharedHostConfig();
    Expect(shared.find("local-proxy.example") == std::string::npos &&
           shared.find("network_proxy_host") == std::string::npos,
           "shared a per-user proxy endpoint");
    Write(service, shared);
    const auto machine = ConfigCenter(service.string()).GetNetworkProxy();
    Expect(machine.host.empty() && machine.port == 0 &&
           machine.BypassTunnels() == (proxy.mode == Proxy::Mode::direct),
           "machine lost the local direct-route choice");
    Expect(gui.ApplySharedHostConfig(shared) == 0 && gui.GetNetworkProxy() == proxy,
           "machine config overwrote user proxy");
  }
  Write(service, "[Settings]\nshared_identity_config_version=1\n");
  Expect(ConfigCenter(service.string()).GetNetworkProxy().BypassTunnels(),
         "old unattended profile did not inherit the direct mode default");
}

void TestHostedFilePermission(const fs::path& dir) {
  fs::create_directories(dir);
  const auto path = dir / "config.ini";
  ConfigCenter fresh(path.string());
  Expect(fresh.HostFileTransferAllowed(), "a fresh host should allow file transfer by default");
  Write(path, "[Settings]\nhost_file_transfer_allowed=invalid\n");
  ConfigCenter host(path.string());
  Expect(!host.HostFileTransferAllowed(), "malformed file permission granted access");
  Expect(host.SetHostFileTransferAllowed(true) == 0 && ConfigCenter(path.string()).HostFileTransferAllowed(),
         "file permission was not enabled on disk");
  std::string portable, error;
  Expect(host.ExportPortablePreferences(portable, error) &&
         !Json::parse(portable).at("preferences").contains("host_file_transfer_allowed"),
         "file permission leaked into portable settings");
  const auto shared = host.ExportSharedHostConfig();
  Expect(host.SetHostFileTransferAllowed(false) == 0 &&
         host.ImportPortablePreferences(portable, error) && host.ApplySharedHostConfig(shared) == 0 &&
         !ConfigCenter(path.string()).HostFileTransferAllowed(),
         "imported settings restored a withdrawn local permission");
  fs::rename(dir, dir.string() + "-moved");
  Write(dir, "not a directory");
  Expect(host.SetHostFileTransferAllowed(true) != 0 && !host.HostFileTransferAllowed(),
         "failed save granted file transfer");
}

void TestLanWakeMacSharing(const fs::path& dir) {
  fs::create_directories(dir);
  const auto path = dir / "config.ini";
  ConfigCenter fresh(path.string());
  Expect(fresh.ShareLanWakeMac(), "new profile changed the existing wake MAC default");

  Write(path, "[Settings]\nunrelated_future_key=keep-me\n");
  ConfigCenter legacy(path.string());
  Expect(legacy.ShareLanWakeMac(), "old profile without wake policy was opted out");
  Expect(legacy.SetShareLanWakeMac(false) == 0 && !legacy.ShareLanWakeMac() &&
         Read(path).find("keep-me") != std::string::npos,
         "did not persist wake privacy preference or preserve unrelated settings");
  ConfigCenter reopened(path.string());
  Expect(!reopened.ShareLanWakeMac(), "wake privacy preference did not survive restart");

  std::string portable, error;
  Expect(fresh.ExportPortablePreferences(portable, error) &&
         !Json::parse(portable).at("preferences").contains("share_lan_wake_mac") &&
         reopened.ImportPortablePreferences(portable, error) &&
         !reopened.ShareLanWakeMac(),
         "export/import must not transfer or overwrite local Wake MAC sharing");
  Expect(reopened.SetShareLanWakeMac(true) == 0 &&
         ConfigCenter(path.string()).ShareLanWakeMac(),
         "reset to the historical wake MAC preference was not persisted");

  Write(path, "[Settings]\nshare_lan_wake_mac=not-a-boolean\n");
  Expect(!ConfigCenter(path.string()).ShareLanWakeMac(),
         "malformed explicit disclosure setting should fail closed");
  const auto invalid_path = dir / "invalid.ini";
  Write(invalid_path, "[WrongSection]\nshare_lan_wake_mac=false\n");
  ConfigCenter invalid(invalid_path.string());
  const auto invalid_bytes = Read(invalid_path);
  Expect(!invalid.IsRemoteAssistAllowed() && invalid.SetRemoteAssistAllowed(true) != 0 &&
         !invalid.ShareLanWakeMac() && invalid.SetShareLanWakeMac(true) != 0 &&
         !invalid.ShareLanWakeMac() && Read(invalid_path) == invalid_bytes,
         "unreadable profile must not disclose or be overwritten");

  const auto blocked = dir / "blocked";
  fs::create_directory(blocked);
  ConfigCenter cannot_write((blocked / "config.ini").string());
  Expect(cannot_write.SetShareLanWakeMac(false) == 0, "could not set fixture preference");
  fs::rename(blocked, dir / "old-blocked");
  Write(blocked, "not a directory");
  Expect(cannot_write.SetShareLanWakeMac(true) != 0 && !cannot_write.ShareLanWakeMac(),
         "failed commit must keep false in memory");
  const auto original = dir / "old-blocked" / "config.ini";
  Expect(!ConfigCenter(original.string()).ShareLanWakeMac(),
         "failed commit unexpectedly rewrote previous persisted state");
}

void TestMigrationAndFiles(const fs::path& dir) {
  fs::create_directory(dir);
  const auto path = dir / "config.ini";
  const auto workspace = dir / "deskhub.json";
  const auto window = dir / "deskhub.json.window";
  const auto resolutions = dir / "remote_display_resolutions.json";
  const auto aliases = dir / "recent_connection_aliases.json";
  const auto portable = dir / crossdesk::PathFromUtf8("设置.json");
  const auto legacy_wall = Json{{"version", 2},
      {"members", {{{"id", kLegacyId}, {"group", "office wall"}}}},
      {"wall_ids", {kLegacyId}}, {"device_order", {kLegacyId}},
      {"stream_settings", {{"resolution", 2}, {"frame_rate", 8}, {"bandwidth_mbps", 50}}}}.dump();
  const auto legacy_geometry = R"({"version":3,"width":1340,"height":870,"wall_y":-440})";
  const auto legacy_res = Json{{"version", 1}, {"devices", {{kDevice,
      {{{"display_key", kNativeMonitor}, {"width", 1600}, {"height", 900}}}}}}}.dump();
  const auto legacy_aliases = Json{{"aliases", {{kLegacyId, "Main studio"}}}}.dump();
  Write(workspace, legacy_wall);
  Write(window, legacy_geometry);
  Write(resolutions, legacy_res);
  Write(aliases, legacy_aliases);
  Write(path, std::string("[Settings]\nvideo_bitrate_tiers=[{\"name\":\"Low\",\"mbps\":7},"
      "{\"name\":\"Auto label\",\"mbps\":0},{\"name\":\"Fast\",\"mbps\":40}]\n") +
      "network_overlay_config={\"x_ratio\":0.15,\"y_ratio\":0.8,\"x_logical\":123,\"width\":170}\n" +
      "device_cursor_mode=" + Json{{kDevice, 2}}.dump() + "\n" +
      "signal_server_host=private.invalid\nsignal_server_port=9099\n" +
      "enable_self_hosted=true\ntrusted_devices_only=true\n" +
      "file_transfer_save_path=/local/folder\nautostart_tray_migrated=true\n" +
      "last_update_check_minute=50000\nunrelated_future_key=preserve-me\n");

  ConfigCenter source(path.string());
  const auto wall = source.GetDeskHubStreamSettings();
  Expect(wall.resolution == 2 && wall.frame_rate == 15 && wall.bandwidth_mbps == 50,
         "legacy DeskHub preferences were lost");
  Expect(Json::parse(source.GetDeskHubWorkspace()).at("members")[0].at("id") == kLegacyId,
         "legacy workspace membership was lost");
  Expect(Json::parse(source.GetWindowLayout()).at("wall_y") == -440,
         "legacy window position was lost");
  Expect(source.GetRecentConnectionAlias(kLegacyId) == "Main studio" &&
         source.SetRecentConnectionAlias(kLegacyId, "新工作台") == 0,
         "legacy alias missing or not editable");
  Expect(source.GetDeviceCursorMode(kDevice) == 2, "legacy per-device cursor was lost");
  const auto saved = source.GetRemoteDisplayPreferences(kDevice);
  Expect(saved.size() == 1 && saved[0].display_key == kNativeMonitor &&
         saved[0].resolution.width == 1600, "legacy display preference was lost");
  const auto overlay = source.GetNetworkOverlayConfig();
  Expect(overlay.x_ratio == 0.15f && overlay.y_ratio == 0.8f && overlay.x_logical == 123 &&
         overlay.width == 170, "legacy overlay anchor or size was lost");
  const auto tiers = source.GetBitrateTiers();
  Expect(tiers == std::vector<ConfigCenter::BitrateTierConfig>{{"Auto label", 0}, {"Low", 7}, {"Fast", 40}},
         "legacy tiers were reordered other than the Auto row");
  Expect(source.SetVideoBitrateCapBps(kDevice, 7'000'000) == 0 &&
         source.SetPortForwardAllowlist("trusted/local-trust-material", {22}) == 0 &&
         source.SetPortForwardRules(kDevice, {{43210, 22}}) == 0,
         "could not seed optional preferences and local port configuration");
  std::string error;
  Expect(source.ExportPortablePreferencesFile(portable, error), "could not export settings file");
  const auto exported = Read(portable);
  for (const auto& forbidden : {kDevice, kLegacyId, kNativeMonitor, std::string("174265389"),
      std::string("private.invalid"), std::string("new-device-trust"), std::string("trusted_devices_only"),
      std::string("device_port_forward"), std::string("local-trust-material"),
      std::string("last_update_check_minute"), std::string("autostart_tray_migrated"),
      std::string("file_transfer_save_path"), std::string("/local/folder"),
      std::string("office wall"), std::string("新工作台")}) {
    Expect(exported.find(forbidden) == std::string::npos, "local-only data leaked into export");
  }
  Expect(!source.ExportPortablePreferencesFile(path, error), "export may not overwrite canonical settings");
  Expect(!source.ExportPortablePreferencesFile(workspace, error), "export may not overwrite migration source");
  Expect(!source.ExportPortablePreferencesFile(aliases, error), "export may not overwrite history aliases");
  const auto identity = dir / "identity.JSON";
  Write(identity, R"({"device_id":"local-only"})");
  Expect(!source.ExportPortablePreferencesFile(identity, error) &&
         Read(identity) == R"({"device_id":"local-only"})",
         "export may not overwrite identity stores or unrelated JSON files");
  Expect(source.ExportPortablePreferencesFile(portable, error) && Read(portable) == exported,
         "export must be able to replace an existing preferences snapshot");
  Expect(Read(workspace) == legacy_wall && Read(window) == legacy_geometry &&
         Read(resolutions) == legacy_res && Read(aliases) == legacy_aliases,
         "ordinary persistence rewrote legacy source files");

  // Change the legacy copies after migration. They are no longer a source.
  Write(resolutions, R"({"version":1,"devices":{}})");
  Write(workspace, R"({"version":2,"members":[],"wall_ids":[]})");
  ConfigCenter reopened(path.string());
  Expect(reopened.GetRecentConnectionAlias(kLegacyId) == "新工作台" &&
         reopened.SetRecentConnectionAlias(kLegacyId, "") == 0,
         "changed alias did not survive reopen or could not be removed");
  Expect(reopened.GetRemoteDisplayPreferences(kDevice).size() == 1 &&
         !Json::parse(reopened.GetDeskHubWorkspace()).at("members").empty() &&
         reopened.GetVideoBitrateCapBps(kDevice) == 7'000'000 &&
         ConfigCenter(path.string()).GetRecentConnectionAlias(kLegacyId).empty(),
         "obsolete source overrode canonical settings");

  const auto dest_dir = dir / "recipient";
  fs::create_directory(dest_dir);
  const auto dest_path = dest_dir / "config.ini";
  Write(dest_path, "[Settings]\nsignal_server_host=recipient.invalid\nsignal_server_port=444\n"
                   "enable_self_hosted=true\ntrusted_devices_only=true\n");
  ConfigCenter recipient(dest_path.string());
  Expect(recipient.SetRecentConnectionAlias(kLegacyId, "recipient name") == 0 &&
         recipient.SetFileTransferSavePath("/recipient") == 0 &&
         recipient.SetPortForwardAllowlist("trusted/recipient", {80}) == 0,
         "could not seed recipient local choices");
  Expect(recipient.ImportPortablePreferencesFile(portable, error), "could not import exported settings");
  ConfigCenter persisted(dest_path.string());
  Expect(persisted.GetBitrateTiers() == tiers && persisted.GetNetworkOverlayConfig() == overlay &&
         persisted.GetDeviceCursorMode(kDevice) == 2 &&
         persisted.GetVideoBitrateCapBps(kDevice) == 7'000'000 &&
         persisted.GetDeskHubStreamSettings().frame_rate == 15,
         "portable values did not persist across reopen");
  const auto displays = persisted.GetRemoteDisplayPreferences(kDevice);
  Expect(displays.size() == 1 && displays[0].display_key != kNativeMonitor &&
         ConfigCenter::MatchesDisplayPreferenceKey(kNativeMonitor, displays[0].display_key) &&
         !ConfigCenter::MatchesDisplayPreferenceKey("new monitor", displays[0].display_key),
         "the imported mode no longer identifies its monitor");
  Expect(persisted.GetSignalServerHost() == "recipient.invalid" && persisted.IsSelfHosted() &&
         persisted.IsTrustedDevicesOnly() && persisted.GetFileTransferSavePath() == "/recipient" &&
         persisted.GetRecentConnectionAlias(kLegacyId) == "recipient name" &&
         persisted.GetPortForwardAllowlist("trusted/recipient") == std::set<std::uint16_t>{80},
         "import altered recipient's local choices");
}

void TestInvalidAndAtomic(const fs::path& dir) {
  fs::create_directory(dir);
  const auto path = dir / "config.ini";
  const auto file = dir / "import.json";
  ConfigCenter config(path.string());
  Expect(config.SetLanguage(ConfigCenter::LANGUAGE::JAPANESE) == 0, "could not seed local language");
  std::string payload, error;
  Expect(config.ExportPortablePreferences(payload, error), "could not export initial profile");
  auto valid = Json::parse(payload);
  valid["preferences"]["language"] = 0;
  const auto original = Read(path);
  const auto rejects = [&](const std::string& bad) {
    Write(file, bad);
    Expect(!config.ImportPortablePreferencesFile(file, error) && !error.empty(), "invalid settings accepted");
    Expect(config.GetLanguage() == ConfigCenter::LANGUAGE::JAPANESE && Read(path) == original,
           "failed import partially modified memory or disk");
  };
  for (const auto& [field, invalid] : std::initializer_list<std::pair<const char*, Json>>{
           {"default_bitrate_mbps", std::numeric_limits<std::uint64_t>::max()},
           {"show_network_overlay", 1}, {"video_frame_rate_preference", 31},
           {"device_wheel_sensitivity", Json{{kDevice, 180}}},
           {"device_stream_window_sizes", Json{{kDevice, {0, 500}}}},
           {"network_overlay_active_preset", "missing"}, {"enable_ip_direct", false}}) {
    auto bad = valid;
    bad["preferences"][field] = invalid;
    rejects(bad.dump());
  }
  {
    auto bad = valid;
    bad["preferences"]["network_overlay_config"]["opacity_percent"] = 5;
    rejects(bad.dump());
  }
  {
    auto bad = valid;
    std::swap(bad["preferences"]["bitrate_tiers"][0], bad["preferences"]["bitrate_tiers"][1]);
    rejects(bad.dump());
  }
  {
    auto bad = valid;
    bad["version"] = 2;
    rejects(bad.dump());
  }
  rejects("{\"version\":1," + valid.dump().substr(1));
  rejects(valid.dump() + '\0' + "trailing bytes");
  rejects(std::string(ConfigCenter::kMaxPortablePreferencesBytes + 1, ' '));
  rejects(std::string(100, '[') + std::string(100, ']'));

  // A directory occupying the canonical path makes replacement fail on POSIX
  // and Windows, even for the owner. Preserve the previous file separately.
  const auto prior = dir / "original.ini";
  fs::rename(path, prior);
  fs::create_directory(path);
  const ConfigCenter unreadable(path.string());
  Expect(!unreadable.ProfileReady() && !unreadable.IsRemoteAssistAllowed(),
         "an unreadable existing profile must block startup and keep assistance disabled");
  Write(file, valid.dump());
  Expect(!config.ImportPortablePreferencesFile(file, error) && !error.empty() &&
         config.GetLanguage() == ConfigCenter::LANGUAGE::JAPANESE &&
         Read(prior) == original && fs::is_directory(path),
         "a failed atomic replacement published staged preferences");
  fs::remove(path);
  fs::rename(prior, path);
  Expect(config.SetPauseVideoWhenMinimized(false) == 0 &&
         ConfigCenter(path.string()).GetLanguage() == ConfigCenter::LANGUAGE::JAPANESE,
         "an ordinary save later published the previously rejected data");
  Expect(config.ImportPortablePreferencesFile(file, error) &&
         ConfigCenter(path.string()).GetLanguage() == ConfigCenter::LANGUAGE::CHINESE,
         "valid settings could not be imported after write access returned");
}

void TestPeerExchange(const fs::path& dir) {
  using namespace crossdesk::settings_sync;
  fs::create_directories(dir / "viewer");
  fs::create_directories(dir / "host");
  const auto viewer_path = (dir / "viewer" / "config.ini").string();
  const auto host_path = (dir / "host" / "config.ini").string();
  ConfigCenter viewer(viewer_path), host(host_path);
  Expect(viewer.SetLanguage(ConfigCenter::LANGUAGE::JAPANESE) == 0 &&
         viewer.SetDeviceCursorMode(kDevice, 2) == 0 &&
         host.SetLanguage(ConfigCenter::LANGUAGE::CHINESE) == 0,
         "could not prepare distinct peer settings");
  std::string error;
  const auto snapshot = [&](ConfigCenter& store) {
    std::string bytes;
    Expect(store.ExportPortablePreferences(bytes, error), "could not export peer settings");
    return bytes;
  };
  const auto deliver = [](const Frame& outgoing, auto receive) {
    const auto bytes = Encode(outgoing);
    const auto incoming = Decode(bytes);
    Expect(incoming.has_value(), "the other peer could not read a sync frame");
    receive(*incoming);
    return true;
  };
  const auto now = Clock::time_point{};
  Request controller;
  const auto begin = [&](Kind direction) {
    const auto frame = controller.Begin(direction, now);
    Expect(frame.has_value(), "a new action must start a sync request");
    std::optional<Offer> pending;
    deliver(*frame, [&](const Frame& incoming) {
      if (auto offer = Offer::Begin(incoming)) pending.emplace(std::move(*offer));
    });
    Expect(pending.has_value(), "host did not stage the incoming request");
    return std::move(*pending);
  };
  const auto receive_reply = [&](const Frame& frame) { controller.Receive(frame, now); };
  const auto viewer_json = snapshot(viewer);
  const auto host_json = snapshot(host);
  const auto stage_push = [&](Offer& offer) {
    Expect(SendSnapshot(offer.id, viewer_json, [&](const Frame& frame) {
      return deliver(frame, [&](const Frame& chunk) {
        Expect(offer.Append(chunk), "host did not accept the matching push chunk");
      });
    }) && offer.Ready(), "host did not stage the push snapshot");
  };

  auto declined = begin(Kind::push);
  stage_push(declined);
  Expect(snapshot(host) == host_json, "staging a push changed the host before consent");
  deliver({Kind::result, declined.id, Code::denied, {}}, receive_reply);
  const auto denial = controller.Take(now);
  Expect(denial && denial->code == Code::denied && snapshot(host) == host_json,
         "declining a push must preserve the host settings");
  deliver({Kind::result, declined.id, Code::ok, {}}, receive_reply);
  Expect(!controller.Take(now), "a response to a finished request restarted it");

  auto push = begin(Kind::push);
  stage_push(push);
  Expect(host.ImportPortablePreferences(push.TakeSnapshot(), error), "approved push did not import");
  deliver({Kind::result, push.id, Code::ok, {}}, receive_reply);
  const auto pushed = controller.Take(now);
  ConfigCenter persisted_host(host_path);
  Expect(pushed && pushed->code == Code::ok && snapshot(persisted_host) == viewer_json,
         "push did not preserve the initiating peer's exact portable JSON on disk");

  Expect(host.SetVideoFrameRatePreference(120) == 0, "could not change preferences on the host");
  const auto changed = snapshot(host);
  Expect(changed != viewer_json, "the pull fixture did not change");
  const auto pull = begin(Kind::pull);
  Expect(!controller.Take(now), "a pull changed the requesting peer before consent");
  Expect(SendSnapshot(pull.id, changed, [&](const Frame& frame) {
    return deliver(frame, receive_reply);
  }), "the host could not send its approved snapshot");
  const auto pulled = controller.Take(now);
  Expect(pulled && pulled->code == Code::ok && pulled->snapshot == changed &&
         viewer.ImportPortablePreferences(pulled->snapshot, error), "approved pull did not import");
  ConfigCenter persisted_viewer(viewer_path);
  Expect(snapshot(persisted_viewer) == changed,
         "pull did not preserve the granting peer's exact portable JSON on disk");
}

void TestRoundtripProperty(const fs::path& dir) {
  fs::create_directory(dir);
  ConfigCenter sender((dir / "source.ini").string());
  ConfigCenter target((dir / "target.ini").string());
  std::mt19937 generator(14);
  std::uniform_int_distribution<int> bitrate(1, 100), percent(10, 500), cursor(0, 2);
  std::string first, second, error;
  for (int i = 0; i < 24; ++i) {
    ConfigCenter::NetworkOverlayConfig overlay;
    overlay.x_ratio = static_cast<float>(i) / 23.0f;
    if (i % 2 == 0) overlay.y_logical = 123.5f + static_cast<float>(i);
    overlay.show_codec = i % 3 == 0;
    overlay.editable = i % 5 == 0;
    auto settings = sender.GetDesktopPreferences();
    settings.default_bitrate_mbps = bitrate(generator);
    settings.default_cursor_mode = cursor(generator);
    Expect(sender.SetDesktopPreferences(settings) == 0 &&
           sender.SetInputSensitivity(kDevice, percent(generator), percent(generator)) == 0 &&
           sender.SetNetworkOverlayPresetState({{"彩色", overlay}}, "彩色") == 0 &&
           sender.SetBitrateTiers({{"Automatic", 0}, {"B", bitrate(generator)}, {"A", bitrate(generator)}}) == 0 &&
           sender.ExportPortablePreferences(first, error) &&
           target.ImportPortablePreferences(first, error) &&
           target.ExportPortablePreferences(second, error) && first == second,
           "typed settings failed an export/import/export round trip");
  }
}
}  // namespace

int main() {
  try {
    TempDirectory temp;
    TestInitialSignalingBinding(temp.path / "binding");
    TestLanWakeMacSharing(temp.path / "wake-sharing");
    TestLocalDesktopPreferences(temp.path / "local-preferences");
    TestHeadlessVirtualDisplay(temp.path / "headless-display");
    TestProxyRouteHandoff(temp.path / "network-route");
    TestHostedFilePermission(temp.path / "host-file-permission");
    TestMigrationAndFiles(temp.path / "migrate");
    TestInvalidAndAtomic(temp.path / "invalid");
    TestPeerExchange(temp.path / "peer");
    TestRoundtripProperty(temp.path / "property");
    std::cout << "Portable settings round-trip, migration and atomicity tests passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
