#pragma once

namespace crossdesk {

// The requested source determines both capture and cache visibility. Missing
// wallpaper data must never grant permission to save a desktop frame.
enum class RemotePreviewMode { Disabled, Wallpaper, Screenshot };

}  // namespace crossdesk
