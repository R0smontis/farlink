/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-28
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _APP_VERSION_H_
#define _APP_VERSION_H_

#include <string>

namespace crossdesk {

// Display-only peer version advertised in host information. Update manifests
// are not parsed by this library; each platform owns its update policy.
bool IsValidAppVersion(const std::string& version);

}  // namespace crossdesk

#endif
