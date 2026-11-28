#pragma once
#include "SharedMemory.h"

namespace OpenBB {

bool InstallCoreHooks(SharedControlBlock* shm) noexcept;
void UninstallCoreHooks() noexcept;
void PollIdleHeartbeat() noexcept;
bool IsUnloadRequested() noexcept;

} // namespace OpenBB
