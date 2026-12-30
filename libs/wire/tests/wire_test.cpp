#include <cstring>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>

#include <app_version.h>
#include <display_stream_id.h>
#include <file_transfer_format.h>
#include <remote_action.h>
#include <stream_names.h>

namespace {

bool Expect(bool condition, const char* message) {
  if (condition) return true;
  std::cerr << message << '\n';
  return false;
}

}  // namespace

int main() {
  bool ok = true;

  ok &= Expect(static_cast<int>(crossdesk::ControlType::invalid) == -1 &&
                   static_cast<int>(crossdesk::ControlType::mouse) == 0 &&
                   static_cast<int>(crossdesk::ControlType::keyboard) == 1 &&
                   static_cast<int>(crossdesk::ControlType::audio_capture) == 2 &&
                   static_cast<int>(crossdesk::ControlType::host_infomation) == 3 &&
                   static_cast<int>(crossdesk::ControlType::display_id) == 4 &&
                   static_cast<int>(crossdesk::ControlType::service_status) == 5 &&
                   static_cast<int>(crossdesk::ControlType::service_command) == 6 &&
                   static_cast<int>(crossdesk::ControlType::keyboard_state) == 7 &&
                   static_cast<int>(crossdesk::ControlType::cursor_state) == 8 &&
                   static_cast<int>(crossdesk::ControlType::privacy_command) == 9 &&
                   static_cast<int>(crossdesk::ControlType::privacy_status) == 10,
               "ControlType wire values changed");
  ok &= Expect(static_cast<int>(crossdesk::RemoteCursorShape::default_cursor) ==
                       0 &&
                   static_cast<int>(crossdesk::RemoteCursorShape::pointer) == 3 &&
                   static_cast<int>(crossdesk::RemoteCursorShape::nwse_resize) ==
                       28,
               "remote cursor wire values changed");
  ok &= Expect(sizeof(crossdesk::FileChunkHeader) == 31 &&
                   sizeof(crossdesk::FileTransferAck) == 28,
               "file transfer wire structure size changed");

  crossdesk::RemoteAction unset_action{};
  ok &= Expect(unset_action.type == crossdesk::ControlType::invalid,
               "default RemoteAction should be invalid");
  ok &= Expect(unset_action.to_json().empty(),
               "invalid RemoteAction should not be serialized");

  crossdesk::RemoteAction parsed_invalid{};
  ok &= Expect(!parsed_invalid.from_json("{\"type\":-1}"),
               "invalid RemoteAction JSON should be rejected");

  crossdesk::RemoteAction microphone{};
  microphone.type = crossdesk::ControlType::microphone_request;
  microphone.microphone = {17, false, crossdesk::MicrophoneReply::off};
  crossdesk::RemoteAction received_voice{};
  ok &= Expect(received_voice.from_json(microphone.to_json()) &&
                   !received_voice.microphone.enable && received_voice.microphone.id == 17,
               "closing the microphone must retain the request id and release the stream");
  ok &= Expect(!received_voice.from_json(R"({"type":34,"microphone":{"id":17,"enable":"true"}})") &&
                   !received_voice.from_json(R"({"type":35,"microphone":{"id":0,"reply":2}})") &&
                   !received_voice.from_json(R"({"type":35,"microphone":{"id":17,"reply":99}})"),
               "invalid microphone consent or status must be rejected");

  using crossdesk::MicrophoneReply;
  microphone.type = crossdesk::ControlType::microphone_status;
  for (const auto reason : {MicrophoneReply::cable_input_silent, MicrophoneReply::cable_output_silent,
                            MicrophoneReply::cable_app_silent}) {
    microphone.microphone.reply = reason;
    const auto status = microphone.to_json();
    ok &= Expect(status.find("\"reply\":4") != std::string::npos &&
                     received_voice.from_json(status) && received_voice.microphone.id == 17 &&
                     received_voice.microphone.reply == reason,
                 "silent route must retain legacy no_output and round-trip its reason");
  }
  ok &= Expect(received_voice.from_json(R"({"type":35,"microphone":{"id":17,"reply":4}})") &&
                   received_voice.microphone.reply == MicrophoneReply::no_output,
               "legacy no_output must still decode");
  ok &= Expect(received_voice.from_json(R"({"type":35,"microphone":{"id":17,"reply":2,"silent":"app"}})") &&
                   received_voice.microphone.reply == MicrophoneReply::playing,
               "a supplemental silence reason cannot change a different reply");
  crossdesk::RemoteAction unknown_action{};
  unknown_action.type = static_cast<crossdesk::ControlType>(999);
  ok &= Expect(unknown_action.to_json().empty(),
               "unknown RemoteAction type should not be serialized");

  crossdesk::RemoteAction mouse{};
  mouse.type = crossdesk::ControlType::mouse;
  mouse.m = {0.25f, 0.75f, -1, crossdesk::MouseFlag::wheel_vertical};
  crossdesk::RemoteAction parsed_mouse{};
  ok &= Expect(parsed_mouse.from_json(mouse.to_json()),
               "mouse JSON should decode");
  ok &= Expect(parsed_mouse.type == crossdesk::ControlType::mouse &&
                   parsed_mouse.m.x == mouse.m.x &&
                   parsed_mouse.m.y == mouse.m.y &&
                   parsed_mouse.m.s == mouse.m.s &&
                   parsed_mouse.m.flag == mouse.m.flag,
               "mouse JSON round trip changed fields");

  crossdesk::RemoteAction cursor{};
  cursor.type = crossdesk::ControlType::cursor_state;
  cursor.cs = {42, true, crossdesk::RemoteCursorShape::pointer,
               true, 0.25f, 0.75f, 0.001f, -0.002f, 1, true};
  crossdesk::RemoteAction parsed_cursor{};
  ok &= Expect(parsed_cursor.from_json(cursor.to_json()) &&
                   parsed_cursor.type == crossdesk::ControlType::cursor_state &&
                   parsed_cursor.cs.seq == cursor.cs.seq &&
                   parsed_cursor.cs.visible == cursor.cs.visible &&
                   parsed_cursor.cs.shape == cursor.cs.shape &&
                   parsed_cursor.cs.position_valid &&
                   parsed_cursor.cs.x == cursor.cs.x &&
                   parsed_cursor.cs.y == cursor.cs.y &&
                   parsed_cursor.cs.visual_offset_x ==
                       cursor.cs.visual_offset_x &&
                   parsed_cursor.cs.visual_offset_y ==
                       cursor.cs.visual_offset_y &&
                   parsed_cursor.cs.display_id == cursor.cs.display_id &&
                   parsed_cursor.cs.position_update,
               "cursor state JSON round trip changed position fields");

  crossdesk::RemoteAction legacy_cursor{};
  ok &= Expect(legacy_cursor.from_json(
                   "{\"type\":8,\"cursor_state\":{\"seq\":1,"
                   "\"visible\":true,\"shape\":0}}") &&
                   !legacy_cursor.cs.position_valid &&
                   legacy_cursor.cs.position_update &&
                   legacy_cursor.cs.display_id == -1,
               "legacy cursor state JSON should remain compatible");

  crossdesk::RemoteAction shape_only_cursor{};
  shape_only_cursor.type = crossdesk::ControlType::cursor_state;
  shape_only_cursor.cs = cursor.cs;
  shape_only_cursor.cs.position_update = false;
  crossdesk::RemoteAction parsed_shape_only_cursor{};
  ok &= Expect(parsed_shape_only_cursor.from_json(
                   shape_only_cursor.to_json()) &&
                   !parsed_shape_only_cursor.cs.position_update &&
                   parsed_shape_only_cursor.cs.shape == cursor.cs.shape,
               "shape-only cursor state should preserve update semantics");

  crossdesk::RemoteAction command{};
  command.type = crossdesk::ControlType::service_command;
  crossdesk::RemoteAction parsed_command{};
  using crossdesk::ServiceCommandFlag;
  for (auto flag : {ServiceCommandFlag::send_sas, ServiceCommandFlag::lock_workstation,
                    ServiceCommandFlag::shutdown, ServiceCommandFlag::reboot}) {
    command.c.flag = flag;
    ok &= Expect(parsed_command.from_json(command.to_json()) &&
                     parsed_command.type == crossdesk::ControlType::service_command &&
                     parsed_command.c.flag == flag,
                 "service command JSON round trip failed");
  }
  for (const char* flag : {"-1", "4", "258", "4294967299", "2.5", "true", "\"3\""}) {
    ok &= Expect(!parsed_command.from_json(std::string(R"({"type":6,"service_command":{"flag":)") +
                                           flag + "}}"),
                 "invalid flag must not narrow to an authorized service command");
  }

  char display_name[] = "Built-in Display";
  char* display_names[] = {display_name};
  int left[] = {0};
  int top[] = {0};
  int right[] = {2560};
  int bottom[] = {1600};
  crossdesk::RemoteAction host{};
  host.type = crossdesk::ControlType::host_infomation;
  std::strcpy(host.i.host_name, "Test Mac");
  std::strcpy(host.i.app_version, "1.5.3-2-20260928");
  std::strcpy(host.i.capture_method, "ScreenCaptureKit");
  host.i.platform = crossdesk::HostPlatform::MacOS;
  host.i.data_only = true;
  host.i.gamepad_ticket = 4294967299ULL;
  host.i.voice_route = 1;
  host.i.host_name_size = std::strlen(host.i.host_name);
  host.i.display_list = display_names;
  host.i.display_num = 1;
  host.i.left = left;
  host.i.top = top;
  host.i.right = right;
  host.i.bottom = bottom;
  crossdesk::RemoteAction parsed_host{};
  ok &= Expect(parsed_host.from_json(host.to_json()) &&
                   parsed_host.i.data_only && parsed_host.i.display_num == 1 &&
                   parsed_host.i.gamepad_ticket == 4294967299ULL && parsed_host.i.voice_route == 1 &&
                   std::string(parsed_host.i.host_name) == "Test Mac" &&
                   std::string(parsed_host.i.app_version) == "1.5.3-2-20260928" &&
                   std::string(parsed_host.i.capture_method) == "ScreenCaptureKit" &&
                   parsed_host.i.platform == crossdesk::HostPlatform::MacOS &&
                   std::string(parsed_host.i.display_list[0]) ==
                       "Built-in Display" &&
                   parsed_host.i.right[0] == 2560 &&
                   parsed_host.i.bottom[0] == 1600,
               "host information JSON round trip failed");
  crossdesk::FreeRemoteAction(parsed_host);

  host.i.supports_session_virtual_display = true;
  host.i.session_virtual_display_limit = 4;
  host.i.supports_native_virtual_mode = true;
  host.session_virtual_modes = {{1920, 1080, 60}, {3840, 2160, 120}};
  ok &= Expect(parsed_host.from_json(host.to_json()) &&
                   parsed_host.i.session_virtual_display_limit == 4 &&
                   parsed_host.i.supports_native_virtual_mode &&
                   parsed_host.session_virtual_modes == host.session_virtual_modes,
               "Mac virtual display cap or creation modes were dropped");
  crossdesk::FreeRemoteAction(parsed_host);
  host.i.session_virtual_display_limit = 0;
  host.i.supports_native_virtual_mode = false;
  host.session_virtual_modes.clear();
  ok &= Expect(parsed_host.from_json(host.to_json()) &&
                   parsed_host.i.supports_session_virtual_display &&
                   !parsed_host.i.supports_native_virtual_mode &&
                   !parsed_host.i.session_virtual_display_limit && parsed_host.session_virtual_modes.empty(),
               "legacy Mac inherited a previous host's virtual display capabilities");
  crossdesk::FreeRemoteAction(parsed_host);

  auto advertised = crossdesk::MakeHostInformation("Host", {}, true,
                                                   "1.5.3-20260928");
  ok &= Expect(parsed_host.from_json(advertised.to_json()) &&
                   !parsed_host.i.data_only && std::string(parsed_host.i.app_version) == "1.5.3-20260928",
               "host factory should advertise the app version");
  crossdesk::FreeRemoteAction(parsed_host);
  crossdesk::FreeRemoteAction(advertised);

  // The platform is optional metadata, not a requirement for connecting.
  for (const auto& platform : std::vector<std::string>{
           "windows", "linux", "macos", "ios", "android", "harmonyos", "unknown"}) {
    advertised = crossdesk::MakeHostInformation(
        "Host", {}, true, "1.8.1-beta.8.pre.123.10",
        crossdesk::ParseHostPlatform(platform));
    const auto message = advertised.to_json();
    ok &= Expect(message.find("\"platform\":\"" + platform + "\"") !=
                     std::string::npos,
                 "host factory must advertise the canonical platform string");
    ok &= Expect(parsed_host.from_json(message) &&
                     crossdesk::HostPlatformName(parsed_host.i.platform) == platform,
                 "host platform must survive a JSON round trip");
    ok &= Expect(crossdesk::IsValidAppVersion(parsed_host.i.app_version) &&
                     std::string(parsed_host.i.app_version) == "1.8.1-beta.8.pre.123.10",
                 "host version must retain both pre counters on all platforms");
    crossdesk::FreeRemoteAction(parsed_host);
    crossdesk::FreeRemoteAction(advertised);
  }

  for (const auto& platform_field : std::vector<std::string>{
           "", ",\"platform\":null", ",\"platform\":123", ",\"platform\":true",
           ",\"platform\":[]", ",\"platform\":{}", ",\"platform\":\"\"",
           ",\"platform\":\"future-os\"", ",\"platform\":\"windows\\u0000extra\"",
           ",\"platform\":\"" + std::string(256, 'x') + "\""}) {
    const auto message =
        "{\"type\":3,\"host_info\":{\"host_name\":\"Legacy\","
        "\"display_num\":1,\"displays\":[{\"name\":\"Screen\",\"left\":0,"
        "\"top\":0,\"right\":1920,\"bottom\":1080}]" + platform_field + "}}";
    parsed_host.i.platform = crossdesk::HostPlatform::Windows;
    ok &= Expect(parsed_host.from_json(message) &&
                     parsed_host.i.platform == crossdesk::HostPlatform::Unknown &&
                     std::string(parsed_host.i.host_name) == "Legacy" &&
                     parsed_host.i.display_num == 1 &&
                     parsed_host.i.right[0] == 1920 && parsed_host.i.bottom[0] == 1080,
                 "missing or invalid platform must be unknown without losing host info");
    crossdesk::FreeRemoteAction(parsed_host);
  }
  advertised = crossdesk::MakeHostInformation("Legacy", {}, false);
  ok &= Expect(advertised.i.platform == crossdesk::HostPlatform::Unknown &&
                   advertised.to_json().find("\"platform\":\"unknown\"") !=
                       std::string::npos,
               "unspecified platform must be advertised as unknown");
  crossdesk::FreeRemoteAction(advertised);

  // Missing and malformed optional versions must not break legacy host info.
  for (const auto& version_field : std::vector<std::string>{
           "", ",\"app_version\":null", ",\"app_version\":123",
           ",\"app_version\":\"\"",
           ",\"app_version\":\"1.5.3\\u0000unexpected\"",
           ",\"app_version\":\"" + std::string(64, '1') + "\""}) {
    const auto message =
        "{\"type\":3,\"host_info\":{\"host_name\":\"Legacy\","
        "\"display_num\":0,\"displays\":[]" + version_field + "}}";
    ok &= Expect(parsed_host.from_json(message) &&
                     parsed_host.i.app_version[0] == '\0',
                 "unknown optional app version should remain empty");
    crossdesk::FreeRemoteAction(parsed_host);
  }
  advertised = crossdesk::MakeHostInformation("Host", {}, false,
                                              std::string(64, '1'));
  ok &= Expect(advertised.i.app_version[0] == '\0',
               "oversized app version must not be truncated");
  crossdesk::FreeRemoteAction(advertised);

  // Optional capture metadata must not make legacy or malformed peers unusable.
  for (const auto& capture_field : std::vector<std::string>{
           "", ",\"capture_method\":null", ",\"capture_method\":123",
           ",\"capture_method\":true", ",\"capture_method\":[]",
           ",\"capture_method\":{}", ",\"capture_method\":\"\"",
           ",\"capture_method\":\"DXGI\\u0000unexpected\"",
           ",\"capture_method\":\"" + std::string(32, 'x') + "\""}) {
    const auto message =
        "{\"type\":3,\"host_info\":{\"host_name\":\"Legacy\","
        "\"display_num\":0,\"displays\":[]" + capture_field + "}}";
    std::strcpy(parsed_host.i.capture_method, "stale");
    ok &= Expect(parsed_host.from_json(message) &&
                     parsed_host.i.capture_method[0] == '\0' &&
                     std::string(parsed_host.i.host_name) == "Legacy",
                 "missing or malformed capture metadata must clear without losing host info");
    crossdesk::FreeRemoteAction(parsed_host);
  }
  advertised = crossdesk::MakeHostInformation("Host", {}, false);
  ok &= Expect(advertised.i.capture_method[0] == '\0',
               "host factory must initialize unknown capture metadata");
  const std::string longest_capture_method(31, 'x');
  std::memcpy(advertised.i.capture_method, longest_capture_method.c_str(),
              longest_capture_method.size() + 1);
  ok &= Expect(parsed_host.from_json(advertised.to_json()) &&
                   parsed_host.i.capture_method == longest_capture_method,
               "capture metadata must preserve the full bounded field");
  crossdesk::FreeRemoteAction(parsed_host);
  crossdesk::FreeRemoteAction(advertised);

  // --- Relative mouse (game mode) wire contract ---
  ok &= Expect(static_cast<int>(crossdesk::MouseFlag::move_relative) ==
                       static_cast<int>(crossdesk::MouseFlag::wheel_horizontal) + 1,
               "move_relative must retain its original wire value");

  crossdesk::RemoteAction relative{};
  relative.type = crossdesk::ControlType::mouse;
  // Normalised wire shape: small fractions of the display extent, exactly
  // what game mode produces.
  relative.m = {0.4f, 0.6f, 0, crossdesk::MouseFlag::move_relative,
                -0.00195312f, 0.00063492f};
  const auto relative_json = relative.to_json();
  crossdesk::RemoteAction parsed_relative{};
  ok &= Expect(parsed_relative.from_json(relative_json) &&
                   parsed_relative.m.flag == crossdesk::MouseFlag::move_relative &&
                   parsed_relative.m.dx == -0.00195312f &&
                   parsed_relative.m.dy == 0.00063492f,
               "relative mouse JSON round trip changed deltas");
  ok &= Expect(relative_json.find("\"dx\":") != std::string::npos &&
                   relative_json.find("\"dy\":") != std::string::npos,
               "relative deltas must serialize as dedicated keys");


  // Absolute moves never carry the new keys, so legacy peers parse byte
  // identical messages to what older builds produced.
  crossdesk::RemoteAction absolute{};
  absolute.type = crossdesk::ControlType::mouse;
  absolute.m = {0.25f, 0.75f, 0, crossdesk::MouseFlag::move, 0, 0};
  const auto absolute_json = absolute.to_json();
  ok &= Expect(absolute_json.find("\"dx\"") == std::string::npos &&
                   absolute_json.find("\"dy\"") == std::string::npos,
               "absolute moves must not carry relative keys");

  // Legacy JSON without dx/dy parses with zero deltas: pre-feature
  // controllers produce exactly this shape.
  crossdesk::RemoteAction legacy_mouse{};
  ok &= Expect(legacy_mouse.from_json(
                   "{\"type\":0,\"mouse\":{\"x\":0.5,\"y\":0.5,"
                   "\"s\":0,\"flag\":0}}") &&
                   legacy_mouse.m.dx == 0.0f && legacy_mouse.m.dy == 0.0f,
               "legacy mouse JSON must default missing deltas to zero");

  // Non-finite deltas can never reach injection.
  crossdesk::RemoteAction invalid_delta{};
  ok &= Expect(!invalid_delta.from_json(
                   "{\"type\":0,\"mouse\":{\"x\":0.5,\"y\":0.5,"
                   "\"s\":0,\"flag\":9,\"dx\":1e999,\"dy\":0}}"),
               "non-finite relative deltas must be rejected");

  // HostInfo capability round trip and legacy absence.
  {
    crossdesk::RemoteAction capable = crossdesk::MakeHostInformation(
        "Host", {}, true, "1.5.3-20260928");
    capable.i.supports_relative_mouse = true;
    capable.i.trackpad_backend = 2;
    capable.i.supports_power_actions = true;
    capable.i.supports_shell_file_drag = true;
    capable.i.supports_file_pause = true;
    capable.i.supports_lan_file_stream = true;
    capable.i.accepts_host_mute_status = true;
    const auto capable_json = capable.to_json();
    crossdesk::RemoteAction parsed_capable{};
    ok &= Expect(parsed_capable.from_json(capable_json) &&
                     parsed_capable.i.supports_relative_mouse,
                 "supports_relative_mouse must survive a JSON round trip");
    ok &= Expect(parsed_capable.i.trackpad_backend == 2, "precision HID capability lost");
    ok &= Expect(parsed_capable.i.supports_lan_file_stream, "file stream capability lost");
    ok &= Expect(parsed_capable.i.supports_power_actions,
                 "host power actions must survive negotiation");
    ok &= Expect(parsed_capable.i.supports_file_pause, "file pause capability must survive negotiation");
    ok &= Expect(parsed_capable.i.supports_shell_file_drag,
                 "compatible peers must negotiate shell drag independently of the file browser");
    ok &= Expect(parsed_capable.i.accepts_host_mute_status,
                 "controller can receive host output reports independently of muting its own output");
    crossdesk::FreeRemoteAction(parsed_capable);
    crossdesk::FreeRemoteAction(capable);
    ok &= Expect(capable_json.find("supports_relative_mouse") != std::string::npos,
                 "supports_relative_mouse must serialize into host info");

    crossdesk::RemoteAction legacy_host{};
    ok &= Expect(legacy_host.from_json(
                     "{\"type\":3,\"host_info\":{\"host_name\":\"Old\","
                     "\"display_num\":0,\"displays\":[]}}") &&
                     !legacy_host.i.supports_lan_file_stream &&
                     legacy_host.i.trackpad_backend == 0 && !legacy_host.i.supports_relative_mouse,
                 "host info without the capability must default to unsupported");
    ok &= Expect(!legacy_host.i.supports_power_actions,
                 "legacy hosts must not receive power actions");
    ok &= Expect(!legacy_host.i.supports_file_pause, "legacy hosts cannot receive hold packets");
    ok &= Expect(!legacy_host.i.supports_shell_file_drag,
                 "legacy peers must not start a native shell drag");
    ok &= Expect(!legacy_host.i.accepts_host_mute_status, "legacy peer must not receive mute status");
    crossdesk::FreeRemoteAction(legacy_host);
  }

  for (auto state : {crossdesk::HostMuteState::unknown, crossdesk::HostMuteState::unmuted,
                     crossdesk::HostMuteState::muted}) {
    crossdesk::RemoteAction report{}, received{};
    report.type = crossdesk::ControlType::host_mute_status;
    report.host_mute_state = state;
    ok &= Expect(received.from_json(report.to_json()) && received.type == report.type &&
                     received.host_mute_state == state, "host output report lost its state");
    ok &= Expect(!received.from_json("{\"type\":38,\"host_mute_status\":3}"),
                 "an unknown wire value must not be interpreted as a muted output");
  }

  const std::string name = "example.txt";
  const std::string payload = "CrossDesk wire";
  const auto encoded = crossdesk::EncodeFileChunk(
      17, 0, payload.size(), payload.data(),
      static_cast<uint32_t>(payload.size()), &name, true, true);
  crossdesk::FileChunkView chunk;
  ok &= Expect(crossdesk::DecodeFileChunk(
                   encoded.data(), encoded.size(), &chunk),
               "file chunk should decode");
  ok &= Expect(chunk.header.file_id == 17 && chunk.file_name == name &&
                   chunk.payload_size == payload.size() &&
                   std::memcmp(chunk.payload, payload.data(), payload.size()) ==
                       0,
               "file chunk round trip changed fields");
  ok &= Expect(!crossdesk::DecodeFileChunk(
                   encoded.data(), encoded.size() - 1, &chunk),
               "truncated file chunk should be rejected");
  ok &= Expect(crossdesk::EncodeFileChunk(
                   17, payload.size() + 1, payload.size(), nullptr, 0, nullptr,
                   false, false)
                   .empty(),
               "file chunk offset beyond total size should be rejected");
  ok &= Expect(crossdesk::EncodeFileChunk(
                   17, payload.size(), payload.size(), payload.data(), 1,
                   nullptr, false, false)
                   .empty(),
               "file chunk payload beyond remaining size should be rejected");
  ok &= Expect(crossdesk::EncodeFileChunk(
                   17, 0, 1, nullptr, 1, nullptr, false, false)
                   .empty(),
               "non-empty file chunk with null payload should be rejected");
  const std::string oversized_name(
      static_cast<std::size_t>(std::numeric_limits<uint16_t>::max()) + 1,
      'x');
  ok &= Expect(crossdesk::EncodeFileChunk(
                   17, 0, 0, nullptr, 0, &oversized_name, true, true)
                   .empty(),
               "oversized file name should be rejected");

  crossdesk::FileTransferAck ack{};
  ack.magic = crossdesk::kFileAckMagic;
  ack.file_id = 17;
  ack.acked_offset = payload.size();
  ack.total_size = payload.size();
  ack.flags = 1;
  const auto encoded_ack = crossdesk::EncodeFileTransferAck(ack);
  crossdesk::FileTransferAck decoded_ack{};
  ok &= Expect(crossdesk::DecodeFileTransferAck(
                   encoded_ack.data(), encoded_ack.size(), &decoded_ack) &&
                   decoded_ack.file_id == ack.file_id &&
                   decoded_ack.acked_offset == ack.acked_offset &&
                   decoded_ack.flags == ack.flags,
               "file acknowledgement round trip failed");
  ok &= Expect(!crossdesk::DecodeFileTransferAck(
                   encoded_ack.data(), encoded_ack.size() - 1, &decoded_ack),
               "short file acknowledgement should be rejected");
  auto invalid_ack = encoded_ack;
  crossdesk::FileTransferAck invalid_ack_value = ack;
  invalid_ack_value.acked_offset = invalid_ack_value.total_size + 1;
  invalid_ack =
      crossdesk::EncodeFileTransferAck(invalid_ack_value);
  ok &= Expect(!crossdesk::DecodeFileTransferAck(
                   invalid_ack.data(), invalid_ack.size(), &decoded_ack),
               "file acknowledgement beyond total size should be rejected");

  ok &= Expect(std::string(crossdesk::kControlStream) ==
                       "control_data" &&
                   std::string(crossdesk::kFileFeedbackStream) ==
                       "file_feedback",
               "stream names changed");
  ok &= Expect(crossdesk::MakeDisplayStreamId(0) == "Display1" &&
                   crossdesk::MakeDisplayStreamId(2) == "Display3" &&
                   crossdesk::IsRegisteredDisplayStreamId("Display2", 2) &&
                   !crossdesk::IsRegisteredDisplayStreamId("Display3", 2),
               "display stream identifiers changed");
  ok &= Expect(crossdesk::DisplayStreamIndex(std::string_view("Display12:video", 9)) == 11,
               "bounded decoder channel label did not resolve to its slot");
  for (const std::string bad : {"Display", "Display0", "Display01", "Display-1",
                                "Display+1", "Display1x", "Display 2", "display1",
                                "Display18446744073709551616"})
    ok &= Expect(!crossdesk::DisplayStreamIndex(bad), "accepted a noncanonical stream label");
  ok &= Expect(!crossdesk::DisplayStreamIndex(std::string_view("Display1\0x", 10)),
               "embedded null accepted in a bounded channel label");
  auto sources = crossdesk::MakeHostInformation("Host", {}, false);
  sources.display_resolutions = {{0, "a", {800, 600}, {}, false, true},
                                 {1, "b", {1920, 1080}, {}, true, true},
                                 {2, "c", {1280, 720}, {}, std::nullopt, true}};
  const auto encoded_sources = sources.to_json();
  ok &= Expect(parsed_host.from_json(encoded_sources) &&
               parsed_host.display_resolutions == sources.display_resolutions,
               "lost the physical, virtual or unreported display source");
  crossdesk::FreeRemoteAction(parsed_host);
  auto future = encoded_sources;
  const auto field = future.find("\"is_virtual\":true");
  if (field != std::string::npos) future.replace(field, 17, "\"is_virtual\":\"unknown\"");
  ok &= Expect(field != std::string::npos && parsed_host.from_json(future) &&
               parsed_host.display_resolutions.size() == 3 &&
               !parsed_host.display_resolutions[1].is_virtual.has_value(),
               "invalid optional source kind broke legacy display modes");
  crossdesk::FreeRemoteAction(parsed_host);
  crossdesk::FreeRemoteAction(sources);
  crossdesk::RemoteAction select{};
  select.type = crossdesk::ControlType::select_display_source;
  select.resolution_change.display_id = 1;
  select.resolution_change.display_key = "host/virtual";
  select.resolution_change.request_id = UINT32_MAX;
  crossdesk::RemoteAction parsed_select{};
  ok &= Expect(parsed_select.from_json(select.to_json()) &&
               parsed_select.type == crossdesk::ControlType::select_display_source &&
               parsed_select.resolution_change.display_id == 1 &&
               parsed_select.resolution_change.display_key == "host/virtual" &&
               parsed_select.resolution_change.request_id == UINT32_MAX,
               "source identity lost in transit");
  select.type = crossdesk::ControlType::display_source_status;
  for (bool accepted : {false, true}) {
    select.resolution_change.accepted = accepted;
    ok &= Expect(parsed_select.from_json(select.to_json()) &&
                 parsed_select.type == crossdesk::ControlType::display_source_status &&
                 parsed_select.resolution_change.request_id == UINT32_MAX &&
                 parsed_select.resolution_change.accepted == accepted,
                 "host acknowledgement was lost or changed");
  }
  for (const char* request : {R"({"type":20,"display_id":1,"request_id":1})",
                              R"({"type":20,"display_id":1,"display_key":"","request_id":1})",
                              R"({"type":20,"display_id":32,"display_key":"screen","request_id":1})",
                              R"({"type":20,"display_id":0,"display_key":"a\u0000b","request_id":1})",
                              R"({"type":20,"display_id":0,"display_key":"screen","request_id":0})",
                              R"({"type":21,"display_id":0,"display_key":"screen","request_id":1})",
                              R"({"type":21,"display_id":0,"display_key":"screen","request_id":1,"accepted":1})"})
    ok &= Expect(!parsed_select.from_json(request), "keyed selection degraded to slot-only");
  crossdesk::RemoteAction dpi{};
  dpi.type = crossdesk::ControlType::display_scale_status;
  dpi.resolution_change = {7, "display/7", {1920, 1080}, 18, true, 200};
  dpi.display_resolutions = {{7, "display/7", {960, 540}, {}, true, true, 200, {100, 200}}};
  ok &= Expect(parsed_select.from_json(dpi.to_json()) &&
               parsed_select.resolution_change.scale_percent == 200 &&
               parsed_select.resolution_change.resolution.width == 1920 &&
               parsed_select.display_resolutions == dpi.display_resolutions,
               "scale reply lost the prior mode precondition or resulting density");
  dpi.resolution_change.scale_percent = 501;
  ok &= Expect(dpi.to_json().empty(), "unsupported density serialized as a valid change");

  crossdesk::RemoteAction virtual_screen{};
  virtual_screen.type = crossdesk::ControlType::session_virtual_display;
  virtual_screen.virtual_display = {4, true, false, {}};
  ok &= Expect(parsed_select.from_json(virtual_screen.to_json()) &&
               parsed_select.virtual_display.create && !parsed_select.virtual_display.accepted,
               "creation command was mistaken for host confirmation");
  virtual_screen.virtual_display.mode = crossdesk::SessionVirtualMode{3840, 2160, 120};
  ok &= Expect(parsed_select.from_json(virtual_screen.to_json()) &&
                   parsed_select.virtual_display.mode == virtual_screen.virtual_display.mode,
               "virtual display creation mode lost");
  for (const auto* bad : {"[]", "[1920,1080]", "[1920,1080,60.5]", "[-1,1080,60]",
                          "[3840,2160,0]", "[4294969216,1080,60]", "[1920,1080,60,0]"}) {
    ok &= Expect(!parsed_select.from_json(std::string(
        R"({"type":32,"virtual_display":{"request_id":1,"create":true,"display_key":"","mode":)") + bad + "}}"),
        "malformed virtual mode accepted");
  }
  virtual_screen.virtual_display.mode.reset();
  ok &= Expect(parsed_select.from_json(virtual_screen.to_json()) && !parsed_select.virtual_display.mode,
               "legacy request inherited a previous creation mode");
  virtual_screen.type = crossdesk::ControlType::session_virtual_display_status;
  virtual_screen.virtual_display = {4, true, true, "display/7"};
  ok &= Expect(parsed_select.from_json(virtual_screen.to_json()) &&
               parsed_select.virtual_display.accepted &&
               parsed_select.virtual_display.display_key == "display/7",
               "confirmed create lost the opaque owner key");
  virtual_screen.virtual_display = {0, true, true, "display/7"};
  ok &= Expect(parsed_select.from_json(virtual_screen.to_json()) &&
               !parsed_select.virtual_display.request_id &&
               parsed_select.virtual_display.display_key == "display/7",
               "retained display was not announced on reconnect");
  ok &= Expect(!parsed_select.from_json(
      R"({"type":32,"virtual_display":{"request_id":0,"create":true,"restored":true,"display_key":""}})"),
      "a controller cannot claim restoration");
  virtual_screen.virtual_display = {5, false, false, "display/7"};
  ok &= Expect(parsed_select.from_json(virtual_screen.to_json()) &&
               !parsed_select.virtual_display.accepted &&
               parsed_select.virtual_display.display_key == "display/7",
               "failed native teardown lost its owned display identity");
  for (const char* bad : {
      R"({"type":32,"virtual_display":{"request_id":1,"create":false,"display_key":""}})",
      R"({"type":32,"virtual_display":{"request_id":1,"create":true,"display_key":"unowned"}})",
      R"({"type":33,"virtual_display":{"request_id":1,"create":true,"display_key":"","accepted":true}})",
      R"({"type":33,"virtual_display":{"request_id":1,"create":false,"display_key":"a\u0000b","accepted":true}})"})
    ok &= Expect(!parsed_select.from_json(bad), "unbound or malformed virtual screen receipt accepted");
  ok &= Expect(crossdesk::ResolveDisplayStreamId(nullptr, 1) == "Display1" &&
                   crossdesk::ResolveDisplayStreamId("invalid", 3, 1) ==
                       "Display2",
               "display stream fallback changed");
  return ok ? 0 : 1;
}
