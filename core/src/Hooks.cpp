#include "Hooks.h"
#include "GameAddresses.h"
#include "StateSync.h"

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstring>

namespace OpenBB {

namespace {

constexpr uint8_t kSigSimTickCall[5]  = { 0xE8, 0x24, 0xF8, 0xFF, 0xFF };
constexpr uint8_t kSigTickBoundary[6] = { 0x01, 0x05, 0xFC, 0xB3, 0xBF, 0x00 };
constexpr uint8_t kSigPreInputs[5]    = { 0x38, 0x5F, 0x30, 0x74, 0x17 };

SharedControlBlock* g_shm             = nullptr;
bool                g_hooksInstalled  = false;
std::atomic<bool>   g_unloadRequested = false;

// Runtime state inside game thread
uint32_t g_simSeed             = DEFAULT_PRNG;
uint32_t g_zeroVelCount        = 0;
uint32_t g_nextCpTick          = 60;
uint32_t g_pauseCooldownTicks  = 0;
uint32_t g_stepRequests        = 0;
bool     g_manualFinishPending = false;
uint8_t* g_cachedPlayerInput   = nullptr;

// Scenario 2 Race-Load Anchor watcher
uintptr_t g_lastSimObj            = 0;
uint32_t  g_lastGlobalTickCount   = 0;
uint32_t  g_loadWatchZeroCount    = 0;
bool      g_loadWatchSeenFreeze   = false;

// High-precision RTA stopwatch (QPC inside hook)
LARGE_INTEGER g_qpcFreq  = {};
LARGE_INTEGER g_qpcStart = {};
bool          g_rtaActive = false;

// Jump targets for naked ASM trampolines
uintptr_t g_origSimPreStep = Game::ADDR_SIM_PRE_STEP_FN;
uintptr_t g_tickRetAddr    = Game::ADDR_TICK_BOUNDARY_RET;
uintptr_t g_inpContAddr    = Game::ADDR_PRE_INPUT_CONT;
uintptr_t g_inpJeAddr      = Game::ADDR_PRE_INPUT_JE;

inline bool IsVelocityZero(const uint8_t* vol) noexcept {
    if (!vol) return true;
    uint32_t vx = 0, vy = 0, vz = 0;
    std::memcpy(&vx, vol + 0x20, 4);
    std::memcpy(&vy, vol + 0x24, 4);
    std::memcpy(&vz, vol + 0x28, 4);
    return (((vx | vy | vz) & 0x7FFFFFFFu) == 0u);
}

inline float ComputePauseAnchorFromLoad(float loadUnfrzClk, uint16_t delayTicks) noexcept {
    uint16_t d = (delayTicks >= 10 && delayTicks <= 300) ? delayTicks : 42;
    float anchor = loadUnfrzClk - (static_cast<float>(d) / 60.0f);
    return (anchor < 0.25f) ? 0.25f : anchor;
}

inline void ApplyPauseClockAndPrng(SharedControlBlock* shm, bool isRecord) noexcept {
    uint32_t seed = shm->prngSeedInit ? shm->prngSeedInit : DEFAULT_PRNG;
    g_simSeed = seed;
    WritePrngTriplet(seed);
    *reinterpret_cast<float*>(Game::ADDR_ACC2_FLOAT) = 0.0f;

    float curClk = *reinterpret_cast<const float*>(Game::ADDR_GLOBAL_CLOCK);
    float targetClk = 10.0f;

    switch (shm->clockMode) {
        case ClockAnchorMode::RaceLoadAuto:
            if (shm->hasRaceLoadAnchor) {
                targetClk = BitsToFloat(shm->activePauseAnchorBits);
            } else {
                // Fallback if DLL was injected after the race had already started
                targetClk = (curClk >= 0.25f) ? curClk : 10.0f;
                shm->activePauseAnchorBits = FloatToBits(targetClk);
            }
            break;

        case ClockAnchorMode::CurrentPause:
            if (isRecord) {
                if (!shm->seenPause) {
                    targetClk = (curClk >= 0.25f) ? curClk : 0.25f;
                    shm->activePauseAnchorBits = FloatToBits(targetClk);
                } else {
                    targetClk = BitsToFloat(shm->activePauseAnchorBits);
                }
            } else {
                targetClk = (shm->activePauseAnchorBits != 0)
                    ? BitsToFloat(shm->activePauseAnchorBits)
                    : ((curClk >= 0.25f) ? curClk : 10.0f);
            }
            break;

        case ClockAnchorMode::Custom:
            targetClk = BitsToFloat(shm->customGlobalClockBits);
            if (targetClk < 0.25f) targetClk = 0.25f;
            shm->activePauseAnchorBits = FloatToBits(targetClk);
            break;
    }

    *reinterpret_cast<float*>(Game::ADDR_GLOBAL_CLOCK) = targetClk;
}

inline void HandlePendingCommands(SharedControlBlock* shm) noexcept {
    if (shm->cmdSeq == shm->cmdAckSeq) return;

    const CoreCommand cmd = shm->command;
    shm->cmdAckSeq = shm->cmdSeq;

    switch (cmd) {
        case CoreCommand::ArmRecord:
            g_manualFinishPending = false;
            g_zeroVelCount        = 0;
            g_pauseCooldownTicks  = 0;
            g_stepRequests        = 0;
            shm->simPaused        = 0;
            shm->endedManual      = 0;
            shm->seenPause        = 0;
            shm->unfreezeDelay    = 0;
            shm->currentTick      = 0;
            shm->finishTick       = 0;
            shm->desyncCount      = 0;
            shm->firstDesyncTick  = 0xFFFFFFFFu;
            shm->recCheckpointCount = 0;
            shm->state            = CoreState::ArmedRec;
            break;

        case CoreCommand::ArmReplay:
            g_manualFinishPending = false;
            g_zeroVelCount        = 0;
            g_pauseCooldownTicks  = 0;
            g_stepRequests        = 0;
            shm->simPaused        = 0;
            shm->seenPause        = 0;
            shm->unfreezeDelay    = 0;
            shm->currentTick      = 0;
            shm->finishTick       = 0;
            shm->desyncCount      = 0;
            shm->firstDesyncTick  = 0xFFFFFFFFu;
            shm->repCheckpointCount = 0;
            if (shm->enforceQuantOnReplay && !shm->fastForwardActive) {
                *reinterpret_cast<uint32_t*>(Game::ADDR_QUANT_BYPASS_FLAG) = 0;
            }
            shm->state = CoreState::ArmedRep;
            break;

        case CoreCommand::ManualFinish:
            if (shm->state == CoreState::Recording || shm->state == CoreState::Replaying) {
                g_manualFinishPending = true;
            }
            break;

        case CoreCommand::CancelToIdle:
            shm->state             = CoreState::Idle;
            shm->simPaused         = 0;
            shm->fastForwardActive = 0;
            g_stepRequests         = 0;
            g_manualFinishPending  = false;
            g_cachedPlayerInput    = nullptr;
            *reinterpret_cast<uint32_t*>(Game::ADDR_QUANT_BYPASS_FLAG) = 0;
            break;

        case CoreCommand::TogglePauseSim:
            shm->simPaused = shm->simPaused ? 0 : 1;
            g_stepRequests = 0;
            break;

        case CoreCommand::StepOneTick:
            shm->simPaused = 1;
            ++g_stepRequests;
            break;

        case CoreCommand::RequestUnload:
            shm->state             = CoreState::Idle;
            shm->simPaused         = 0;
            shm->fastForwardActive = 0;
            *reinterpret_cast<uint32_t*>(Game::ADDR_QUANT_BYPASS_FLAG) = 0;
            g_unloadRequested.store(true, std::memory_order_release);
            break;

        case CoreCommand::ResetLoadAnchor:
            shm->hasRaceLoadAnchor      = 0;
            shm->raceLoadUnfrzClockBits = 0;
            g_loadWatchZeroCount        = 0;
            g_loadWatchSeenFreeze       = false;
            break;

        default:
            break;
    }
}

inline void WatchRaceLoadAnchor(SharedControlBlock* shm, const Game::PlayerPointers& ptrs, int32_t simState) noexcept {
    uintptr_t simObj    = *reinterpret_cast<const uintptr_t*>(Game::ADDR_SIM_INTERNAL_PTR);
    uint32_t  gTickCnt  = *reinterpret_cast<const uint32_t*>(Game::ADDR_GLOBAL_TICK_COUNT);

    if ((Game::IsValidPtr(simObj) && simObj != g_lastSimObj) || gTickCnt < g_lastGlobalTickCount) {
        g_lastSimObj           = simObj;
        shm->hasRaceLoadAnchor = 0;
        g_loadWatchZeroCount   = 0;
        g_loadWatchSeenFreeze  = false;
    }
    g_lastGlobalTickCount = gTickCnt;

    if (shm->hasRaceLoadAnchor || simState != 3 || !ptrs.volatileState) return;

    if (IsVelocityZero(ptrs.volatileState)) {
        ++g_loadWatchZeroCount;
        if (g_loadWatchZeroCount >= 10) {
            g_loadWatchSeenFreeze = true;
        }
    } else if (g_loadWatchSeenFreeze) {
        float loadClk = *reinterpret_cast<const float*>(Game::ADDR_GLOBAL_CLOCK);
        shm->raceLoadUnfrzClockBits = FloatToBits(loadClk);
        if (shm->calibratedRestartDelay == 0) shm->calibratedRestartDelay = 42;
        float anchor = ComputePauseAnchorFromLoad(loadClk, shm->calibratedRestartDelay);
        shm->activePauseAnchorBits = FloatToBits(anchor);
        shm->hasRaceLoadAnchor     = 1;
    } else {
        g_loadWatchZeroCount = 0;
    }
}

inline bool IsCheckpointTick(uint32_t t) noexcept {
    if (t == 1 || t == 2 || t == 3 || t == 4 || t == 5 || t == 10 || t == 30) return true;
    if (t >= 60 && (t % 60) == 0) return true;
    return false;
}

inline void RecordOrCheckHash(SharedControlBlock* shm, const Game::PlayerPointers& ptrs, uint32_t tick) noexcept {
    if (!IsCheckpointTick(tick)) return;
    uint32_t h = ComputePhysicsHash(ptrs);

    if (shm->state == CoreState::Recording) {
        if (shm->recCheckpointCount < MAX_HASH_CPS) {
            HashCheckpoint& cp = shm->recCheckpoints[shm->recCheckpointCount++];
            cp.tick      = tick;
            cp.hashFnv1a = h;
            if (ptrs.volatileState) std::memcpy(cp.pos, ptrs.volatileState + 0x10, 12);
        }
    } else if (shm->state == CoreState::Replaying) {
        if (shm->repCheckpointCount < MAX_HASH_CPS) {
            HashCheckpoint& cp = shm->repCheckpoints[shm->repCheckpointCount++];
            cp.tick      = tick;
            cp.hashFnv1a = h;
            if (ptrs.volatileState) std::memcpy(cp.pos, ptrs.volatileState + 0x10, 12);
        }
        for (uint32_t i = 0; i < shm->recCheckpointCount && i < MAX_HASH_CPS; ++i) {
            if (shm->recCheckpoints[i].tick == tick) {
                if (shm->recCheckpoints[i].hashFnv1a != h) {
                    ++shm->desyncCount;
                    if (shm->firstDesyncTick == 0xFFFFFFFFu) shm->firstDesyncTick = tick;
                }
                break;
            }
        }
    }
}

inline void FinishCurrentRun(SharedControlBlock* shm, uint32_t tick, bool manual) noexcept {
    if (g_rtaActive) {
        LARGE_INTEGER now = {};
        QueryPerformanceCounter(&now);
        shm->rtaSeconds = static_cast<double>(now.QuadPart - g_qpcStart.QuadPart) /
                          static_cast<double>(g_qpcFreq.QuadPart);
        g_rtaActive = false;
    }

    *reinterpret_cast<uint32_t*>(Game::ADDR_QUANT_BYPASS_FLAG) = 0;
    shm->fastForwardActive = 0;
    shm->finishTick        = tick;
    g_cachedPlayerInput    = nullptr;

    if (shm->state == CoreState::Recording) {
        shm->recordedTickCount = tick;
        shm->refFinishTick     = tick;
        shm->endedManual       = manual ? 1 : 0;
        shm->stopAtRefTick     = manual ? 1 : 0;
        shm->state             = CoreState::DoneRec;
    } else if (shm->state == CoreState::Replaying) {
        shm->state             = CoreState::DoneRep;
    }
}

} // namespace

// Called on EVERY frame inside Sim::Tick (0x004CED27) — both in Race (3) and Pause (4)
extern "C" float __stdcall OpenBB_OnSimTickPreGate(float rawDt) noexcept {
    SharedControlBlock* shm = g_shm;
    if (!shm) return rawDt;

    ++shm->coreAliveCounter;
    HandlePendingCommands(shm);

    Game::PlayerPointers ptrs;
    Game::ResolvePlayerPointers(ptrs);

    uintptr_t simObj = *reinterpret_cast<const uintptr_t*>(Game::ADDR_SIM_INTERNAL_PTR);
    int32_t simState = Game::IsValidPtr(simObj)
        ? *reinterpret_cast<const int32_t*>(simObj + 0x24)
        : -1;
    uint8_t flag2C = Game::IsValidPtr(simObj)
        ? *reinterpret_cast<const uint8_t*>(simObj + 0x2C)
        : 0;

    // Handle Pause anchor locking (SimState == 4)
    if (simState == 4) {
        if (shm->state == CoreState::ArmedRec || shm->state == CoreState::ArmedRep) {
            ApplyPauseClockAndPrng(shm, shm->state == CoreState::ArmedRec);
            shm->seenPause = 1;
        } else if (shm->state == CoreState::Recording || shm->state == CoreState::Replaying) {
            g_pauseCooldownTicks = 60;
        }
        UpdateTelemetry(ptrs, shm);
        return rawDt;
    }

    // Detect transition from Armed (Pause->Restart OR direct Scenario 2 race load)
    if ((shm->state == CoreState::ArmedRec || shm->state == CoreState::ArmedRep) &&
        simState == 3 && flag2C == 0) {
        bool allowDirectScenario2 = (shm->state == CoreState::ArmedRec &&
                                     shm->clockMode == ClockAnchorMode::RaceLoadAuto &&
                                     !shm->hasRaceLoadAnchor &&
                                     ptrs.volatileState &&
                                     IsVelocityZero(ptrs.volatileState));

        if (shm->seenPause || allowDirectScenario2) {
            if (shm->state == CoreState::ArmedRec) {
                uint32_t q = (shm->bypassQuantOnRecord || shm->fastForwardActive) ? 1u : 0u;
                *reinterpret_cast<uint32_t*>(Game::ADDR_QUANT_BYPASS_FLAG) = q;
                shm->state = CoreState::WaitFreezeRec;
            } else {
                if (shm->fastForwardActive) {
                    *reinterpret_cast<uint32_t*>(Game::ADDR_QUANT_BYPASS_FLAG) = 1u;
                } else if (shm->enforceQuantOnReplay) {
                    *reinterpret_cast<uint32_t*>(Game::ADDR_QUANT_BYPASS_FLAG) = 0u;
                }
                shm->state = CoreState::WaitFreezeRep;
            }
            g_zeroVelCount       = 0;
            shm->unfreezeDelay   = 0;
            g_simSeed            = shm->prngSeedInit ? shm->prngSeedInit : DEFAULT_PRNG;
            WritePrngTriplet(g_simSeed);
        }
    }

    // Dynamic Fast-Forward quantization toggle during active replay/recording
    if (shm->state == CoreState::Replaying || shm->state == CoreState::Recording) {
        if (shm->fastForwardActive) {
            *reinterpret_cast<uint32_t*>(Game::ADDR_QUANT_BYPASS_FLAG) = 1u;
        } else if (shm->state == CoreState::Replaying && shm->enforceQuantOnReplay) {
            *reinterpret_cast<uint32_t*>(Game::ADDR_QUANT_BYPASS_FLAG) = 0u;
        }
    }

    // Frame Advance gate: freeze physics cleanly by returning 0.0f while DX9 keeps rendering
    if (rawDt > 0.0f && shm->simPaused) {
        if (g_stepRequests > 0) {
            --g_stepRequests;
            return rawDt;
        }
        UpdateTelemetry(ptrs, shm);
        return 0.0f;
    }

    // Keep telemetry fresh in Idle
    if (shm->state == CoreState::Idle || shm->state == CoreState::DoneRec || shm->state == CoreState::DoneRep) {
        UpdateTelemetry(ptrs, shm);
    }

    return rawDt;
}

// Called synchronously at 0x004CED4E on every active physics tick (before 18 Sim::Task phases)
extern "C" void __stdcall OpenBB_OnTickBoundary() noexcept {
    SharedControlBlock* shm = g_shm;
    if (!shm) return;

    uintptr_t simObj = *reinterpret_cast<const uintptr_t*>(Game::ADDR_SIM_INTERNAL_PTR);
    if (!Game::IsValidPtr(simObj)) return;
    int32_t simState = *reinterpret_cast<const int32_t*>(simObj + 0x24);
    uint8_t flag2C   = *reinterpret_cast<const uint8_t*>(simObj + 0x2C);
    if (simState != 3) return;

    Game::PlayerPointers ptrs;
    bool hasVol = Game::ResolvePlayerPointers(ptrs);

    // Always keep Scenario 2 Race-Load Anchor watcher updated
    WatchRaceLoadAnchor(shm, ptrs, simState);

    switch (shm->state) {
        case CoreState::WaitFreezeRec:
        case CoreState::WaitFreezeRep: {
            g_simSeed = StepDeterministicPrng(g_simSeed);
            ++shm->unfreezeDelay;
            if (!hasVol) return;

            if (IsVelocityZero(ptrs.volatileState)) {
                ++g_zeroVelCount;
                if (g_zeroVelCount >= 10) {
                    shm->state = (shm->state == CoreState::WaitFreezeRec)
                        ? CoreState::WaitUnfreezeRec
                        : CoreState::WaitUnfreezeRep;
                }
            } else {
                g_zeroVelCount = 0;
            }
            UpdateTelemetry(ptrs, shm);
            return;
        }

        case CoreState::WaitUnfreezeRec:
        case CoreState::WaitUnfreezeRep: {
            g_simSeed = StepDeterministicPrng(g_simSeed);
            ++shm->unfreezeDelay;
            if (!hasVol || IsVelocityZero(ptrs.volatileState)) {
                UpdateTelemetry(ptrs, shm);
                return;
            }

            // EXACT UNFREEZE TICK (t = 0) — BEFORE all 18 Sim::Task phases execute!
            const bool isReplay = (shm->state == CoreState::WaitUnfreezeRep);

            shm->currentTick   = 0;
            shm->finishTick    = 0;
            shm->inputHookHits = 0;
            shm->shiftCount    = 0;
            g_nextCpTick       = 60;
            g_pauseCooldownTicks = 0;
            g_cachedPlayerInput  = ptrs.iInput;

            if (isReplay && !shm->fastForwardActive && shm->enforceQuantOnReplay) {
                *reinterpret_cast<uint32_t*>(Game::ADDR_QUANT_BYPASS_FLAG) = 0u;
            }

            // Lock all 3 PRNGs at t = 0
            g_simSeed = shm->prngSeedInit ? shm->prngSeedInit : DEFAULT_PRNG;
            WritePrngTriplet(g_simSeed);

            float unfrzClk = *reinterpret_cast<const float*>(Game::ADDR_GLOBAL_CLOCK);
            shm->unfreezeClockBits = FloatToBits(unfrzClk);

            // Scenario 2 -> Scenario 1 calibration
            if (!isReplay && shm->clockMode == ClockAnchorMode::RaceLoadAuto) {
                if (!shm->hasRaceLoadAnchor) {
                    shm->raceLoadUnfrzClockBits = shm->unfreezeClockBits;
                    if (shm->calibratedRestartDelay == 0) shm->calibratedRestartDelay = 42;
                    shm->activePauseAnchorBits = FloatToBits(
                        ComputePauseAnchorFromLoad(unfrzClk, shm->calibratedRestartDelay));
                    shm->hasRaceLoadAnchor = 1;
                } else if (shm->seenPause && shm->unfreezeDelay >= 10 && shm->unfreezeDelay <= 300) {
                    shm->calibratedRestartDelay = static_cast<uint16_t>(shm->unfreezeDelay);
                    float loadClk = BitsToFloat(shm->raceLoadUnfrzClockBits);
                    shm->activePauseAnchorBits = FloatToBits(
                        ComputePauseAnchorFromLoad(loadClk, shm->calibratedRestartDelay));
                }
            }

            // Full 8-block v13 state capture/restore
            if (!isReplay) {
                CaptureRaceState(ptrs, shm);
            } else {
                RestoreRaceState(ptrs, shm);
            }

            QueryPerformanceCounter(&g_qpcStart);
            g_rtaActive = true;

            shm->state = isReplay ? CoreState::Replaying : CoreState::Recording;
            UpdateTelemetry(ptrs, shm);
            return;
        }

        case CoreState::Recording:
        case CoreState::Replaying: {
            if (g_pauseCooldownTicks > 0) --g_pauseCooldownTicks;

            g_simSeed = StepDeterministicPrng(g_simSeed);
            uint32_t tick = ++shm->currentTick;

            if (g_rtaActive) {
                LARGE_INTEGER now = {};
                QueryPerformanceCounter(&now);
                shm->rtaSeconds = static_cast<double>(now.QuadPart - g_qpcStart.QuadPart) /
                                  static_cast<double>(g_qpcFreq.QuadPart);
            }

            RecordOrCheckHash(shm, ptrs, tick);
            UpdateTelemetry(ptrs, shm);

            // Target tick stop / Rollback-to-Frame-Advance trigger
            if (shm->targetStopTick > 0 && tick >= shm->targetStopTick) {
                if (shm->pauseAtTargetTick) {
                    shm->fastForwardActive = 0;
                    *reinterpret_cast<uint32_t*>(Game::ADDR_QUANT_BYPASS_FLAG) = 0u;
                    shm->simPaused      = 1;
                    shm->targetStopTick = 0;
                    // Switch Replay -> Recording seamlessly if user wants to overwrite from here!
                    return;
                } else {
                    FinishCurrentRun(shm, tick, true);
                    return;
                }
            }

            // Manual finish or tape capacity limit
            if (g_manualFinishPending) {
                g_manualFinishPending = false;
                FinishCurrentRun(shm, tick, true);
                return;
            }
            if (tick >= MAX_TAPE_TICKS - 10) {
                FinishCurrentRun(shm, tick, false);
                return;
            }

            // Replay auto-stop when Run #1 ended manually
            if (shm->state == CoreState::Replaying && shm->stopAtRefTick &&
                shm->refFinishTick > 0 && tick >= shm->refFinishTick) {
                FinishCurrentRun(shm, tick, true);
                return;
            }

            // Replay timeout guard (refFinishTick + 300 ticks)
            if (shm->state == CoreState::Replaying && shm->refFinishTick > 0 &&
                tick >= shm->refFinishTick + 300) {
                FinishCurrentRun(shm, 0xFFFFFFFFu, false);
                return;
            }

            // Automatic finish line detection ([SimObj + 0x2C] != 0 after 120 ticks)
            if (g_pauseCooldownTicks == 0 && flag2C != 0 && tick >= 120) {
                if (shm->state == CoreState::Replaying && shm->refFinishTick > 60 &&
                    tick < shm->refFinishTick - 60 && hasVol && IsVelocityZero(ptrs.volatileState)) {
                    return; // ignore transient pause/reset flag
                }
                FinishCurrentRun(shm, tick, false);
            }
            return;
        }

        default:
            return;
    }
}

// Called at 0x0041B3D0 inside AIVehicleHuman::UpdateInputs
extern "C" void __stdcall OpenBB_OnPreProcessInputs(uint8_t* ediInputPlayer, uint8_t* gameEsp) noexcept {
    SharedControlBlock* shm = g_shm;
    if (!shm) return;

    const CoreState st = shm->state;
    if (st != CoreState::WaitFreezeRec && st != CoreState::WaitUnfreezeRec &&
        st != CoreState::Recording &&
        st != CoreState::WaitFreezeRep && st != CoreState::WaitUnfreezeRep &&
        st != CoreState::Replaying) {
        return;
    }

    uint8_t* iInput = ediInputPlayer - 0x19F4;

    // Fast cached player verification (falls back to full resolution during wait states)
    if (g_cachedPlayerInput != nullptr && (st == CoreState::Recording || st == CoreState::Replaying)) {
        if (iInput != g_cachedPlayerInput) return;
    } else {
        Game::PlayerPointers ptrs;
        if (!Game::ResolvePlayerPointers(ptrs) || ptrs.iInput != iInput) return;
    }

    constexpr uint32_t kPlayerOffs[13] = {
        0x24, 0x28, 0x2C, 0x34, 0x38,
        0x40, 0x44, 0x48, 0x4C, 0x50, 0x54, 0x58, 0x5C
    };

    if (st == CoreState::WaitFreezeRec || st == CoreState::WaitUnfreezeRec ||
        st == CoreState::WaitFreezeRep || st == CoreState::WaitUnfreezeRep) {
        for (uint32_t off : kPlayerOffs) {
            *reinterpret_cast<uint32_t*>(ediInputPlayer + off) = 0;
        }
        ediInputPlayer[0x30] = 0;
        ediInputPlayer[0x6C] = 0;
        ediInputPlayer[0x6D] = 0;
        *reinterpret_cast<uint32_t*>(iInput + 0x1854) = 0;
        *reinterpret_cast<uint32_t*>(iInput + 0x1858) = 0;
        gameEsp[0x18] = 0;
        *reinterpret_cast<uint32_t*>(gameEsp + 0x20) = 0;
        *reinterpret_cast<uint32_t*>(gameEsp + 0x40) = 0;
        return;
    }

    ++shm->inputHookHits;
    const uint32_t tick = shm->currentTick;
    if (tick >= MAX_TAPE_TICKS) return;

    InputFrame& frame = shm->tape[tick];

    if (st == CoreState::Recording) {
        for (int i = 0; i < 13; ++i) {
            frame.playerFields[i] = *reinterpret_cast<const uint32_t*>(ediInputPlayer + kPlayerOffs[i]);
        }
        frame.iInput1854   = *reinterpret_cast<const uint32_t*>(iInput + 0x1854);
        frame.iInput1858   = *reinterpret_cast<const uint32_t*>(iInput + 0x1858);
        frame.stack64      = *reinterpret_cast<const uint32_t*>(gameEsp + 0x40);
        frame.stack44Shift = *reinterpret_cast<const uint32_t*>(gameEsp + 0x20);
        if (frame.stack44Shift != 0) ++shm->shiftCount;

        frame.stack3C = gameEsp[0x18];
        frame.edi30   = ediInputPlayer[0x30];
        frame.edi6C   = ediInputPlayer[0x6C];
        frame.edi6D   = ediInputPlayer[0x6D];
    } else {
        for (int i = 0; i < 13; ++i) {
            *reinterpret_cast<uint32_t*>(ediInputPlayer + kPlayerOffs[i]) = frame.playerFields[i];
        }
        *reinterpret_cast<uint32_t*>(iInput + 0x1854) = frame.iInput1854;
        *reinterpret_cast<uint32_t*>(iInput + 0x1858) = frame.iInput1858;
        *reinterpret_cast<uint32_t*>(gameEsp + 0x40) = frame.stack64;
        *reinterpret_cast<uint32_t*>(gameEsp + 0x20) = frame.stack44Shift;
        if (frame.stack44Shift != 0) ++shm->shiftCount;

        gameEsp[0x18]        = frame.stack3C;
        ediInputPlayer[0x30] = frame.edi30;
        ediInputPlayer[0x6C] = frame.edi6C;
        ediInputPlayer[0x6D] = frame.edi6D;
    }
}

// ============================================================================
// Naked x86 Trampolines (full GPR + FXSAVE/FXRSTOR preservation)
// ============================================================================

__declspec(naked) void Hook_SimTickPreGate() {
    __asm {
        call g_origSimPreStep           // xmm0 = rawDt
        pushfd
        pushad
        cld
        mov ebx, esp
        sub esp, 528
        and esp, -16
        fxsave [esp]
        movss dword ptr [esp + 512], xmm0
        fninit
        push dword ptr [esp + 512]
        call OpenBB_OnSimTickPreGate           // returns final dt in ST(0)
        fstp dword ptr [esp + 512]
        fxrstor [esp]
        movss xmm0, dword ptr [esp + 512]
        mov esp, ebx
        popad
        popfd
        ret
    }
}

__declspec(naked) void Hook_TickBoundary() {
    __asm {
        add dword ptr ds:[0x00BFB3FC], eax
        pushfd
        pushad
        cld
        mov ebx, esp
        sub esp, 512
        and esp, -16
        fxsave [esp]
        fninit
        call OpenBB_OnTickBoundary
        fxrstor [esp]
        mov esp, ebx
        popad
        popfd
        jmp g_tickRetAddr
    }
}

__declspec(naked) void Hook_PreProcessInputs() {
    __asm {
        pushfd
        pushad
        cld
        mov ebx, esp                    // gameEsp = ebx + 0x24
        sub esp, 512
        and esp, -16
        fxsave [esp]
        fninit
        lea eax, [ebx + 0x24]
        push eax                        // arg2: gameEsp
        push edi                        // arg1: ediInputPlayer
        call OpenBB_OnPreProcessInputs
        fxrstor [esp]
        mov esp, ebx
        popad
        popfd
        cmp byte ptr [edi + 0x30], bl
        je inp_je_branch
        jmp g_inpContAddr
    inp_je_branch:
        jmp g_inpJeAddr
    }
}

namespace {

bool VerifyBytes(uintptr_t addr, const uint8_t* expected, size_t len) noexcept {
    return std::memcmp(reinterpret_cast<const void*>(addr), expected, len) == 0;
}

bool WritePatch(uintptr_t addr, const uint8_t* data, size_t len) noexcept {
    DWORD oldProt = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(addr), len, PAGE_EXECUTE_READWRITE, &oldProt)) {
        return false;
    }
    std::memcpy(reinterpret_cast<void*>(addr), data, len);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(addr), len);
    DWORD dummy = 0;
    VirtualProtect(reinterpret_cast<void*>(addr), len, oldProt, &dummy);
    return true;
}

} // namespace

bool InstallCoreHooks(SharedControlBlock* shm) noexcept {
    if (g_hooksInstalled) return true;
    g_shm = shm;
    QueryPerformanceFrequency(&g_qpcFreq);

    if (!VerifyBytes(Game::ADDR_SIM_TICK_CALL,      kSigSimTickCall,  sizeof(kSigSimTickCall)) ||
        !VerifyBytes(Game::ADDR_TICK_BOUNDARY,      kSigTickBoundary, sizeof(kSigTickBoundary)) ||
        !VerifyBytes(Game::ADDR_PRE_PROCESS_INPUTS, kSigPreInputs,    sizeof(kSigPreInputs))) {
        shm->lastErrorCode = 1; // Signature mismatch
        return false;
    }

    uint8_t callPatch[5] = { 0xE8, 0, 0, 0, 0 };
    int32_t relCall = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(&Hook_SimTickPreGate) - (Game::ADDR_SIM_TICK_CALL + 5));
    std::memcpy(callPatch + 1, &relCall, 4);

    uint8_t tickPatch[6] = { 0xE9, 0, 0, 0, 0, 0x90 };
    int32_t relTick = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(&Hook_TickBoundary) - (Game::ADDR_TICK_BOUNDARY + 5));
    std::memcpy(tickPatch + 1, &relTick, 4);

    uint8_t inpPatch[5] = { 0xE9, 0, 0, 0, 0 };
    int32_t relInp = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(&Hook_PreProcessInputs) - (Game::ADDR_PRE_PROCESS_INPUTS + 5));
    std::memcpy(inpPatch + 1, &relInp, 4);

    if (!WritePatch(Game::ADDR_SIM_TICK_CALL,      callPatch, sizeof(callPatch)) ||
        !WritePatch(Game::ADDR_TICK_BOUNDARY,      tickPatch, sizeof(tickPatch)) ||
        !WritePatch(Game::ADDR_PRE_PROCESS_INPUTS, inpPatch,  sizeof(inpPatch))) {
        UninstallCoreHooks();
        shm->lastErrorCode = 2;
        return false;
    }

    g_hooksInstalled    = true;
    shm->hooksInstalled = 1;
    shm->lastErrorCode  = 0;
    return true;
}

void UninstallCoreHooks() noexcept {
    *reinterpret_cast<uint32_t*>(Game::ADDR_QUANT_BYPASS_FLAG) = 0u;
    if (g_hooksInstalled) {
        WritePatch(Game::ADDR_SIM_TICK_CALL,      kSigSimTickCall,  sizeof(kSigSimTickCall));
        WritePatch(Game::ADDR_TICK_BOUNDARY,      kSigTickBoundary, sizeof(kSigTickBoundary));
        WritePatch(Game::ADDR_PRE_PROCESS_INPUTS, kSigPreInputs,    sizeof(kSigPreInputs));
        g_hooksInstalled = false;
    }
    if (g_shm) {
        g_shm->hooksInstalled = 0;
        g_shm->simPaused      = 0;
    }
}

void PollIdleHeartbeat() noexcept {
    if (!g_shm) return;
    // Allow RequestUnload / CancelToIdle even when in menus (Sim::Tick not running)
    if (g_shm->cmdSeq != g_shm->cmdAckSeq) {
        if (g_shm->command == CoreCommand::RequestUnload ||
            g_shm->command == CoreCommand::CancelToIdle) {
            HandlePendingCommands(g_shm);
        }
    }
}

bool IsUnloadRequested() noexcept {
    return g_unloadRequested.load(std::memory_order_acquire);
}

} // namespace OpenBB
