/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-25
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SCREEN_LOCK_H_
#define _SCREEN_LOCK_H_

#include <string>

namespace crossdesk {

// Called on the application thread. True means the OS accepted the request,
// not that the asynchronous transition has finished.
bool LockScreen();
bool ShutdownSystem(std::string* error = nullptr);
bool RebootSystem(std::string* error = nullptr);

enum class ScreenLockState { unknown, unlocked, locked };
ScreenLockState QueryScreenLock();

}  // namespace crossdesk

#endif
