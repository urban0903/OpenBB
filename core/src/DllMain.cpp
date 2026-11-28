#include "SharedMemory.h"
#include "Hooks.h"

#include <windows.h>
#include <cstring>

namespace {

HMODULE                     g_module     = nullptr;
HANDLE                      g_shmHandle  = nullptr;
OpenBB::SharedControlBlock* g_shmView    = nullptr;
HANDLE                      g_worker     = nullptr;

bool InitSharedMemory() noexcept {
    const DWORD size = static_cast<DWORD>(sizeof(OpenBB::SharedControlBlock));
    g_shmHandle = CreateFileMappingW(
        INVALID_HANDLE_VALUE,
        nullptr,
        PAGE_READWRITE,
        0,
        size,
        OpenBB::SHM_NAME);
    if (!g_shmHandle) return false;

    const bool alreadyExisted = (GetLastError() == ERROR_ALREADY_EXISTS);
    g_shmView = static_cast<OpenBB::SharedControlBlock*>(
        MapViewOfFile(g_shmHandle, FILE_MAP_ALL_ACCESS, 0, 0, size));
    if (!g_shmView) {
        CloseHandle(g_shmHandle);
        g_shmHandle = nullptr;
        return false;
    }

    if (!alreadyExisted || g_shmView->magic != OpenBB::SHM_MAGIC) {
        std::memset(g_shmView, 0, sizeof(OpenBB::SharedControlBlock));
        g_shmView->magic                  = OpenBB::SHM_MAGIC;
        g_shmView->version                = OpenBB::SHM_VERSION;
        g_shmView->clockMode              = OpenBB::ClockAnchorMode::RaceLoadAuto;
        g_shmView->prngSeedInit           = OpenBB::DEFAULT_PRNG;
        g_shmView->enforceQuantOnReplay   = 1;
        g_shmView->calibratedRestartDelay = 42;
        g_shmView->firstDesyncTick        = 0xFFFFFFFFu;
    }
    return true;
}

void CleanupSharedMemory() noexcept {
    if (g_shmView) {
        UnmapViewOfFile(g_shmView);
        g_shmView = nullptr;
    }
    if (g_shmHandle) {
        CloseHandle(g_shmHandle);
        g_shmHandle = nullptr;
    }
}

DWORD WINAPI CoreBootstrapThread(LPVOID) {
    if (!InitSharedMemory()) {
        FreeLibraryAndExitThread(g_module, 1);
        return 1;
    }

    if (!OpenBB::InstallCoreHooks(g_shmView)) {
        Sleep(250);
        CleanupSharedMemory();
        FreeLibraryAndExitThread(g_module, 2);
        return 2;
    }

    while (!OpenBB::IsUnloadRequested()) {
        OpenBB::PollIdleHeartbeat();
        Sleep(50);
    }

    OpenBB::UninstallCoreHooks();
    Sleep(100); // Ensure no game thread remains inside hook trampolines
    CleanupSharedMemory();
    FreeLibraryAndExitThread(g_module, 0);
    return 0;
}

} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = hModule;
        DisableThreadLibraryCalls(hModule);
        g_worker = CreateThread(nullptr, 0, CoreBootstrapThread, nullptr, 0, nullptr);
        if (g_worker) {
            CloseHandle(g_worker);
            g_worker = nullptr;
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        OpenBB::UninstallCoreHooks();
        CleanupSharedMemory();
    }
    return TRUE;
}
