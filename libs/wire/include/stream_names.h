/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-01
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _STREAM_NAMES_H_
#define _STREAM_NAMES_H_

#include <cstddef>

namespace crossdesk {

inline constexpr char kAudioStream[] = "control_audio";
inline constexpr char kMicrophoneStream[] = "farlink_voice";
inline constexpr char kDataStream[] = "data";
inline constexpr char kMouseStream[] = "mouse";
inline constexpr char kKeyboardStream[] = "keyboard";
inline constexpr char kControlStream[] = "control_data";
// MiniRTC's reliable WebRTC control channel uses this legacy callback source.
inline constexpr char kWebControlStream[] = "data-stream";
inline constexpr char kFileStream[] = "file";
inline constexpr char kFileFeedbackStream[] = "file_feedback";
inline constexpr char kClipboardStream[] = "clipboard";
inline constexpr char kClipboardFilesStream[] = "clipboard_files";
inline constexpr char kPortForwardStream[] = "port_forward";
inline constexpr char kSettingsSyncStream[] = "settings_sync";

inline constexpr std::size_t kFileChunkSize = 64 * 1024;
// Negotiated adaptive LAN frames use the RTC minimum, except the final tail.
inline constexpr std::size_t kFileMinPacedChunkSize = 2 * 1024;
inline constexpr std::size_t kMaxClipboardBytes = 128 * 1024;

}  // namespace crossdesk

#endif
