/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-01
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PRIVATE_FILE_H_
#define _PRIVATE_FILE_H_

#include <filesystem>
#include <string>

namespace crossdesk::private_file {
// User-only files, atomic replacement, and rejection of shared/linked stores.
void EnsureDirectory(const std::filesystem::path& directory,
                     bool protect_existing = false);
std::string Read(const std::filesystem::path& path);
// Read an owner-owned legacy file through a pinned handle, restrict its
// permissions in place, and reject links or files larger than 64 KiB. The
// parent directory must already be protected with EnsureDirectory().
std::string ReadLegacyAndRestrict(const std::filesystem::path& path);
void Write(const std::filesystem::path& path, const std::string& text);
}

#endif
