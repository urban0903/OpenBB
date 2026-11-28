#include "StateSync.h"
#include <cstring>

namespace OpenBB {

namespace {

// Exact 91-dword IChassis/SuspensionRacer base offset map (88 v10..v12 + 3 v13 fields)
struct OffsetSpan {
    uint32_t offset;
    uint32_t count; // in dwords
};

constexpr OffsetSpan kChassisCoreSpans[] = {
    { 0x004C, 2  }, // +0x4C, +0x50
    { 0x0070, 1  },
    { 0x007C, 1  },
    { 0x00AC, 1  },
    { 0x00B4, 1  },
    { 0x00BC, 1  },
    { 0x00D0, 2  }, // +0xD0, +0xD4
    { 0x0100, 2  }, // +0x100, +0x104
    { 0x017C, 1  },
    { 0x018C, 2  }, // +0x18C, +0x190
    { 0x01A0, 6  }, // +0x1A0..+0x1B4
    { 0x01D8, 2  }, // +0x1D8, +0x1DC
    { 0x01EC, 6  }, // +0x1EC..+0x200
    { 0x0254, 6  }, // +0x254..+0x268
    { 0x0274, 18 }, // +0x274..+0x2B8
    { 0x02CC, 4  }, // +0x2CC..+0x2D8
    { 0x0338, 1  },
    { 0x034C, 2  }, // +0x34C, +0x350
    { 0x0360, 1  },
    { 0x03C4, 26 }, // +0x3C4..+0x428
    { 0x0450, 1  },
    { 0x04B0, 2  }, // +0x4B0, +0x4B4
    { 0x04E0, 1  },
    { 0x0520, 1  },
};

constexpr uint32_t CountChassisCoreDwords() {
    uint32_t total = 0;
    for (const auto& s : kChassisCoreSpans) total += s.count;
    return total;
}
static_assert(CountChassisCoreDwords() == 91, "kChassisCoreSpans must sum to 91 dwords");

// Safe numerical slices inside each 0xC0 wheel block (skips heap pointers at +0C, +38, +9C, +A0)
constexpr OffsetSpan kWheelSafeSpans[] = {
    { 0x00, 3  }, // +0x00..+0x08
    { 0x10, 10 }, // +0x10..+0x34
    { 0x3C, 24 }, // +0x3C..+0x98
    { 0xA4, 7  }, // +0xA4..+0xBC
};

constexpr uint32_t kEngineOffsets[13] = {
    0x13C, 0x148, 0x14C, 0x150, 0x154, 0x158,
    0x188, 0x18C, 0x190, 0x194, 0x1D4, 0x1EC, 0x1F0
};

constexpr uint32_t kInputPlayerOffsets[5] = { 0x64, 0x6C, 0x78, 0x7C, 0x2C };
constexpr uint32_t kInputBaseOffsets[8]   = {
    0x1868, 0x186C, 0x1878, 0x187C, 0x18E4, 0x18E8, 0x18EC, 0x18FC
};

using SetDamageLevelFn = void(__thiscall*)(void* damageVehicle, uint32_t level);

inline uint32_t ReadU32(const uint8_t* base, uint32_t off) noexcept {
    uint32_t v = 0;
    std::memcpy(&v, base + off, sizeof(uint32_t));
    return v;
}

inline void WriteU32(uint8_t* base, uint32_t off, uint32_t v) noexcept {
    std::memcpy(base + off, &v, sizeof(uint32_t));
}

inline float ReadF32(const uint8_t* base, uint32_t off) noexcept {
    float v = 0.0f;
    std::memcpy(&v, base + off, sizeof(float));
    return v;
}

inline uint32_t Fnv1aUpdate(uint32_t h, const void* data, size_t len) noexcept {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

} // namespace

uint32_t FloatToBits(float f) noexcept {
    uint32_t u = 0;
    std::memcpy(&u, &f, sizeof(uint32_t));
    return u;
}

float BitsToFloat(uint32_t b) noexcept {
    float f = 0.0f;
    std::memcpy(&f, &b, sizeof(float));
    return f;
}

uint32_t StepDeterministicPrng(uint32_t s) noexcept {
    // Exact xorshift polynomial verified in v10..v13
    uint32_t a = s ^ 0x1D872B41u;
    uint32_t c = (a >> 5) ^ a;
    uint32_t d = (c << 27) ^ c ^ a;
    WritePrngTriplet(d);
    return d;
}

void WritePrngTriplet(uint32_t seed) noexcept {
    *reinterpret_cast<uint32_t*>(Game::ADDR_PRNG_1) = seed;
    *reinterpret_cast<uint32_t*>(Game::ADDR_PRNG_2) = seed;
    *reinterpret_cast<uint32_t*>(Game::ADDR_PRNG_3) = seed;
}

uint32_t ComputePhysicsHash(const Game::PlayerPointers& ptrs) noexcept {
    uint32_t h = 2166136261u;
    if (ptrs.volatileState) {
        h = Fnv1aUpdate(h, ptrs.volatileState + 0x00, 16); // Quat
        h = Fnv1aUpdate(h, ptrs.volatileState + 0x10, 12); // Pos
        h = Fnv1aUpdate(h, ptrs.volatileState + 0x20, 12); // Vel
        h = Fnv1aUpdate(h, ptrs.volatileState + 0x30, 12); // AngVel
    }
    if (ptrs.engine) {
        uint32_t rpmU  = ReadU32(ptrs.engine, 0x110);
        uint32_t gearU = ReadU32(ptrs.engine, 0x38);
        h = Fnv1aUpdate(h, &rpmU, 4);
        h = Fnv1aUpdate(h, &gearU, 4);
    }
    return h;
}

void CaptureRaceState(const Game::PlayerPointers& ptrs, SharedControlBlock* shm) noexcept {
    RaceStateSnapshot& snap = shm->initialSnapshot;
    std::memset(&snap, 0, sizeof(snap));

    // 1) VolatileState (+0x00..+0xAF = 44 dwords)
    if (ptrs.volatileState) {
        std::memcpy(snap.volatileState, ptrs.volatileState, sizeof(snap.volatileState));
    }

    // 2) IRigidBody (+0x128 & World InvInertia +0x44..+0x70)
    if (ptrs.rigidBody) {
        snap.rb128 = ReadU32(ptrs.rigidBody, 0x128);
        shm->rawRb128    = snap.rb128;
        shm->targetRb128 = snap.rb128;
        std::memcpy(snap.rbInvInertiaWorld, ptrs.rigidBody + 0x44, sizeof(snap.rbInvInertiaWorld));
    }

    // 3) ISimable (+0x110, +0x11C, +0x124)
    if (ptrs.simable) {
        snap.simableFields[0] = ReadU32(ptrs.simable, 0x110);
        snap.simableFields[1] = ReadU32(ptrs.simable, 0x11C);
        snap.simableFields[2] = ReadU32(ptrs.simable, 0x124);
    }

    // 4) DamageVehicle ([IChassis + 0x334])
    if (ptrs.damageVehicle) {
        snap.damageLevel       = ReadU32(ptrs.damageVehicle, 0x4C);
        shm->rawDamageLevel    = snap.damageLevel;
        shm->targetDamageLevel = snap.damageLevel;
        std::memcpy(snap.damageFilters,      ptrs.damageVehicle + 0x74,  33 * sizeof(uint32_t));
        std::memcpy(snap.damageFilters + 33, ptrs.damageVehicle + 0x110,  4 * sizeof(uint32_t));
    }

    // 5) IChassis / SuspensionRacer (91 core + 71 susp + 176 wheels + 384 arrays)
    if (ptrs.chassis) {
        uint32_t dstIdx = 0;
        for (const auto& sp : kChassisCoreSpans) {
            std::memcpy(snap.chassisCore + dstIdx, ptrs.chassis + sp.offset, sp.count * sizeof(uint32_t));
            dstIdx += sp.count;
        }
        std::memcpy(snap.chassisSusp, ptrs.chassis + 0x580, sizeof(snap.chassisSusp));

        uint32_t wDst = 0;
        for (uint32_t w = 0; w < 4; ++w) {
            const uint8_t* wBase = ptrs.chassis + 0x6BC + w * 0xC0;
            for (const auto& sp : kWheelSafeSpans) {
                std::memcpy(snap.chassisWheels + wDst, wBase + sp.offset, sp.count * sizeof(uint32_t));
                wDst += sp.count;
            }
        }
        std::memcpy(snap.chassisArrays, ptrs.chassis + 0x9BC, sizeof(snap.chassisArrays));
    }

    // 6) IEngine (13 fields)
    if (ptrs.engine) {
        for (uint32_t i = 0; i < 13; ++i) {
            snap.engineFields[i] = ReadU32(ptrs.engine, kEngineOffsets[i]);
        }
    }

    // 7) AIVehicleHuman (5 IInputPlayer + 8 IInput)
    if (ptrs.iInput && ptrs.iInputPlayer) {
        for (uint32_t i = 0; i < 5; ++i) {
            snap.aivhFields[i] = ReadU32(ptrs.iInputPlayer, kInputPlayerOffsets[i]);
        }
        for (uint32_t i = 0; i < 8; ++i) {
            snap.aivhFields[5 + i] = ReadU32(ptrs.iInput, kInputBaseOffsets[i]);
        }
    }

    // 8) Sim::Task scheduler (all 18 phases at 0x00BFC170)
    const auto* heads = reinterpret_cast<const uintptr_t*>(Game::ADDR_SIM_TASK_HEADS);
    uint32_t count = 0;
    for (uint32_t ph = 0; ph < 18 && count < MAX_SIM_TASKS; ++ph) {
        uintptr_t node = heads[ph];
        uint32_t guard = 0;
        while (Game::IsValidPtr(node) && count < MAX_SIM_TASKS && guard++ < 256) {
            const auto* n = reinterpret_cast<const uint8_t*>(node);
            SimTaskEntry& e = snap.simTasks[count++];
            e.rate    = ReadU32(n, 0x00);
            e.target  = ReadU32(n, 0x04);
            e.accum   = ReadU32(n, 0x08);
            e.flags   = ReadU32(n, 0x18);
            e.extra1C = ReadU32(n, 0x1C);
            e.handle  = ReadU32(n, 0x20);
            e.phase   = ph;
            node      = ReadU32(n, 0x14);
        }
    }
    snap.simTaskCount       = count;
    shm->simTasksSaved      = count;
    shm->simTasksMatched    = 0;
    shm->simTasksPhaseFixed = 0;
}

void RestoreRaceState(const Game::PlayerPointers& ptrs, SharedControlBlock* shm) noexcept {
    const RaceStateSnapshot& snap = shm->initialSnapshot;

    // 1) VolatileState
    if (ptrs.volatileState) {
        std::memcpy(ptrs.volatileState, snap.volatileState, sizeof(snap.volatileState));
    }

    // 2) IRigidBody
    if (ptrs.rigidBody) {
        shm->rawRb128    = ReadU32(ptrs.rigidBody, 0x128);
        shm->targetRb128 = snap.rb128;
        WriteU32(ptrs.rigidBody, 0x128, snap.rb128);
        std::memcpy(ptrs.rigidBody + 0x44, snap.rbInvInertiaWorld, sizeof(snap.rbInvInertiaWorld));
    }

    // 3) ISimable
    if (ptrs.simable) {
        WriteU32(ptrs.simable, 0x110, snap.simableFields[0]);
        WriteU32(ptrs.simable, 0x11C, snap.simableFields[1]);
        WriteU32(ptrs.simable, 0x124, snap.simableFields[2]);
    }

    // 4) DamageVehicle (MUST execute BEFORE restoring IChassis!)
    if (ptrs.damageVehicle) {
        uint32_t curLevel      = ReadU32(ptrs.damageVehicle, 0x4C);
        shm->rawDamageLevel    = curLevel;
        shm->targetDamageLevel = snap.damageLevel;
        if (curLevel != snap.damageLevel) {
            auto setLevel = reinterpret_cast<SetDamageLevelFn>(Game::FN_DAMAGE_SET_LEVEL);
            setLevel(ptrs.damageVehicle, snap.damageLevel);
        }
        std::memcpy(ptrs.damageVehicle + 0x74,  snap.damageFilters,      33 * sizeof(uint32_t));
        std::memcpy(ptrs.damageVehicle + 0x110, snap.damageFilters + 33,  4 * sizeof(uint32_t));
    }

    // 5) IChassis / SuspensionRacer
    if (ptrs.chassis) {
        uint32_t srcIdx = 0;
        for (const auto& sp : kChassisCoreSpans) {
            std::memcpy(ptrs.chassis + sp.offset, snap.chassisCore + srcIdx, sp.count * sizeof(uint32_t));
            srcIdx += sp.count;
        }
        std::memcpy(ptrs.chassis + 0x580, snap.chassisSusp, sizeof(snap.chassisSusp));

        uint32_t wSrc = 0;
        for (uint32_t w = 0; w < 4; ++w) {
            uint8_t* wBase = ptrs.chassis + 0x6BC + w * 0xC0;
            for (const auto& sp : kWheelSafeSpans) {
                std::memcpy(wBase + sp.offset, snap.chassisWheels + wSrc, sp.count * sizeof(uint32_t));
                wSrc += sp.count;
            }
        }
        std::memcpy(ptrs.chassis + 0x9BC, snap.chassisArrays, sizeof(snap.chassisArrays));
    }

    // 6) IEngine
    if (ptrs.engine) {
        for (uint32_t i = 0; i < 13; ++i) {
            WriteU32(ptrs.engine, kEngineOffsets[i], snap.engineFields[i]);
        }
    }

    // 7) AIVehicleHuman
    if (ptrs.iInput && ptrs.iInputPlayer) {
        for (uint32_t i = 0; i < 5; ++i) {
            WriteU32(ptrs.iInputPlayer, kInputPlayerOffsets[i], snap.aivhFields[i]);
        }
        for (uint32_t i = 0; i < 8; ++i) {
            WriteU32(ptrs.iInput, kInputBaseOffsets[i], snap.aivhFields[5 + i]);
        }
    }

    // 8) Sim::Task scheduler phase synchronization
    const auto* heads = reinterpret_cast<const uintptr_t*>(Game::ADDR_SIM_TASK_HEADS);
    uint32_t matched = 0;
    uint32_t changed = 0;
    const uint32_t savedCount = (snap.simTaskCount <= MAX_SIM_TASKS) ? snap.simTaskCount : MAX_SIM_TASKS;

    for (uint32_t ph = 0; ph < 18 && savedCount > 0; ++ph) {
        uintptr_t node = heads[ph];
        uint32_t guard = 0;
        while (Game::IsValidPtr(node) && guard++ < 256) {
            auto* n = reinterpret_cast<uint8_t*>(node);
            uint32_t handle = ReadU32(n, 0x20);
            const SimTaskEntry* found = nullptr;

            // Primary match: exact HSIMTASK handle
            for (uint32_t i = 0; i < savedCount; ++i) {
                if (snap.simTasks[i].handle == handle) {
                    found = &snap.simTasks[i];
                    break;
                }
            }
            // Fallback match: (phase, target, rate)
            if (!found) {
                uint32_t target = ReadU32(n, 0x04);
                uint32_t rate   = ReadU32(n, 0x00);
                for (uint32_t i = 0; i < savedCount; ++i) {
                    if (snap.simTasks[i].phase == ph &&
                        snap.simTasks[i].target == target &&
                        snap.simTasks[i].rate == rate) {
                        found = &snap.simTasks[i];
                        break;
                    }
                }
            }

            if (found) {
                ++matched;
                if (ReadU32(n, 0x08) != found->accum) {
                    WriteU32(n, 0x08, found->accum);
                    ++changed;
                }
                WriteU32(n, 0x1C, found->extra1C);
            }
            node = ReadU32(n, 0x14);
        }
    }
    shm->simTasksSaved      = savedCount;
    shm->simTasksMatched    = matched;
    shm->simTasksPhaseFixed = changed;
}

void UpdateTelemetry(const Game::PlayerPointers& ptrs, SharedControlBlock* shm) noexcept {
    uintptr_t simObj = *reinterpret_cast<const uintptr_t*>(Game::ADDR_SIM_INTERNAL_PTR);
    if (Game::IsValidPtr(simObj)) {
        const auto* s = reinterpret_cast<const uint8_t*>(simObj);
        shm->simState = static_cast<int32_t>(ReadU32(s, 0x24));
        shm->flag2C   = s[0x2C];
    } else {
        shm->simState = -1;
        shm->flag2C   = 0;
    }

    shm->quantFlag   = *reinterpret_cast<const uint32_t*>(Game::ADDR_QUANT_BYPASS_FLAG);
    shm->globalClock = *reinterpret_cast<const float*>(Game::ADDR_GLOBAL_CLOCK);
    shm->prngCurrent = *reinterpret_cast<const uint32_t*>(Game::ADDR_PRNG_1);

    if (ptrs.volatileState) {
        std::memcpy(shm->quat,   ptrs.volatileState + 0x00, 16);
        std::memcpy(shm->pos,    ptrs.volatileState + 0x10, 12);
        std::memcpy(shm->vel,    ptrs.volatileState + 0x20, 12);
        std::memcpy(shm->angVel, ptrs.volatileState + 0x30, 12);
    }

    if (ptrs.engine) {
        shm->rpm  = ReadF32(ptrs.engine, 0x110);
        shm->gear = static_cast<int32_t>(ReadU32(ptrs.engine, 0x38));
    }

    if (ptrs.iInput) {
        shm->steer     = ReadF32(ptrs.iInput, 0x1848);
        shm->gas       = ReadF32(ptrs.iInput, 0x184C);
        shm->brake     = ReadF32(ptrs.iInput, 0x1850);
        shm->handbrake = ReadF32(ptrs.iInput, 0x1854);
        shm->clutch    = ReadF32(ptrs.iInput, 0x1858);
        shm->nosActive = ptrs.iInput[0x1860];
    }

    if (ptrs.damageVehicle) {
        shm->rawDamageLevel = ReadU32(ptrs.damageVehicle, 0x4C);
    }

    shm->stateHashFnv1a = ComputePhysicsHash(ptrs);
    ++shm->telemetrySeq;
}

} // namespace OpenBB
