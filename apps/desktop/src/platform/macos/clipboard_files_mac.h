// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <AppKit/AppKit.h>

#include <cstdint>
#include <string>
#include <vector>

namespace crossdesk::macos_clipboard {

// During an automatic download do not publish the Finder trigger file.
// Chat clients may attach that file verbatim. An empty private type also
// prevents an early Paste from sending the previous clipboard content.
inline bool ReserveFileSlot(NSPasteboard* board) {
  [board prepareForNewContentsWithOptions:NSPasteboardContentsCurrentHostOnly];
  return [board setData:[NSData data] forType:@"cn.farlink.files.pending"];
}

inline bool PublishFiles(NSPasteboard* pasteboard, const std::vector<std::string>& paths,
                         uint64_t expected, uint64_t& published) {
  if (paths.empty()) return false;
  NSMutableArray* urls = [NSMutableArray arrayWithCapacity:paths.size()];
  for (const auto& path : paths) {
    if (path.find('\0') != std::string::npos) return false;
    NSString* value = [NSString stringWithUTF8String:path.c_str()];
    if (!value || !value.isAbsolutePath) return false;
    [urls addObject:[NSURL fileURLWithPath:value]];
  }
  if (expected && static_cast<uint64_t>(pasteboard.changeCount) != expected) return false;
  [pasteboard prepareForNewContentsWithOptions:NSPasteboardContentsCurrentHostOnly];
  if (![pasteboard writeObjects:urls]) return false;
  published = static_cast<uint64_t>(pasteboard.changeCount);
  return true;
}

inline void ClearFiles(NSPasteboard* board, uint64_t published) {
  if (published && static_cast<uint64_t>(board.changeCount) == published)
    [board clearContents];
}

}  // namespace crossdesk::macos_clipboard
