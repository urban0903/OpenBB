#pragma once
#include <cstdint>

namespace OpenBB::Game {

// Hook points in nfs.exe (v1.1, ImageBase 0x00400000)
constexpr uintptr_t ADDR_SIM_TICK_CALL      = 0x004CED27; // E8 24 F8 FF FF (call 004CE550)
constexpr uintptr_t ADDR_SIM_PRE_STEP_FN    = 0x004CE550; // Returns dt in xmm0
constexpr uintptr_t ADDR_TICK_BOUNDARY      = 0x004CED4E; // 01 05 FC B3 BF 00 (add [00BFB3FC], eax)
constexpr uintptr_t ADDR_TICK_BOUNDARY_RET  = 0x004CED54;
constexpr uintptr_t ADDR_PRE_PROCESS_INPUTS = 0x0041B3D0; // 38 5F 30 74 17 (cmp [edi+30], bl; je 0041B3EC)
constexpr uintptr_t ADDR_PRE_INPUT_CONT     = 0x0041B3D5;
constexpr uintptr_t ADDR_PRE_INPUT_JE       = 0x0041B3EC;

// Native engine functions
constexpr uintptr_t FN_DAMAGE_SET_LEVEL     = 0x00474DC0; // __thiscall void(void* this, uint32_t level)

// Global singletons & timers
constexpr uintptr_t ADDR_QUANT_BYPASS_FLAG  = 0x00ABAED8; // 0 = Vanilla 3600/4000 Hz, 1 = Bypass
constexpr uintptr_t ADDR_GLOBAL_TICK_COUNT  = 0x00BFB3F4; // Monotonic tick count (zeroed on race load)
constexpr uintptr_t ADDR_GLOBAL_CLOCK       = 0x00BFB3F8; // float32 GlobalClock
constexpr uintptr_t ADDR_TICK_COUNTER_2     = 0x00BFB3FC;
constexpr uintptr_t ADDR_SIM_INTERNAL_PTR   = 0x00BFB400; // Sim::Internal*
constexpr uintptr_t ADDR_ACC2_FLOAT         = 0x00BFC168; // Sim::Update accumulator Acc2
constexpr uintptr_t ADDR_SIM_TASK_HEADS     = 0x00BFC170; // 18 linked list heads (phase 0..17)

// PRNG states (3 independent generators)
constexpr uintptr_t ADDR_PRNG_1             = 0x00A9C904;
constexpr uintptr_t ADDR_PRNG_2             = 0x00A9B86C;
constexpr uintptr_t ADDR_PRNG_3             = 0x00AAC57C;

// Player vehicle array
constexpr uintptr_t ADDR_PLAYER_ARRAY_PTR   = 0x00ACE444;
constexpr uintptr_t ADDR_PLAYER_ARRAY_COUNT = 0x00ACE44C;

// Minimum valid pointer bounds for 32-bit user-mode process
inline bool IsValidPtr(uintptr_t p) noexcept {
    return p >= 0x00010000u && p < 0x7FFF0000u;
}

inline bool IsValidPtr(const void* p) noexcept {
    return IsValidPtr(reinterpret_cast<uintptr_t>(p));
}

struct PlayerPointers {
    uint8_t* simable       = nullptr; // ISimable*
    uint8_t* rigidBody     = nullptr; // IRigidBody*   ([ISimable + 0x4C])
    uint8_t* volatileState = nullptr; // VolatileState* (**([IRigidBody + 0x30]))
    uint8_t* chassis       = nullptr; // IChassis*     ([ISimable + 0xD0])
    uint8_t* damageVehicle = nullptr; // DamageVehicle* ([IChassis + 0x334])
    uint8_t* engine        = nullptr; // IEngine*      ([ISimable + 0xD4])
    uint8_t* iInput        = nullptr; // IInput*       ([ISimable + 0xC8])
    uint8_t* iInputPlayer  = nullptr; // IInput + 0x19F4
};

inline bool ResolvePlayerPointers(PlayerPointers& out) noexcept {
    out = {};
    int32_t count = *reinterpret_cast<const int32_t*>(ADDR_PLAYER_ARRAY_COUNT);
    if (count <= 0) return false;

    uintptr_t arr = *reinterpret_cast<const uintptr_t*>(ADDR_PLAYER_ARRAY_PTR);
    if (!IsValidPtr(arr)) return false;

    uintptr_t pl0 = *reinterpret_cast<const uintptr_t*>(arr);
    if (!IsValidPtr(pl0)) return false;

    uintptr_t sim = *reinterpret_cast<const uintptr_t*>(pl0 - 0x08);
    if (!IsValidPtr(sim)) return false;

    out.simable = reinterpret_cast<uint8_t*>(sim);

    uintptr_t rb = *reinterpret_cast<const uintptr_t*>(sim + 0x4C);
    if (IsValidPtr(rb)) {
        out.rigidBody = reinterpret_cast<uint8_t*>(rb);
        uintptr_t volHolder = *reinterpret_cast<const uintptr_t*>(rb + 0x30);
        if (IsValidPtr(volHolder)) {
            uintptr_t vol = *reinterpret_cast<const uintptr_t*>(volHolder);
            if (IsValidPtr(vol)) {
                out.volatileState = reinterpret_cast<uint8_t*>(vol);
            }
        }
    }

    uintptr_t ch = *reinterpret_cast<const uintptr_t*>(sim + 0xD0);
    if (IsValidPtr(ch)) {
        out.chassis = reinterpret_cast<uint8_t*>(ch);
        uintptr_t dmg = *reinterpret_cast<const uintptr_t*>(ch + 0x334);
        if (IsValidPtr(dmg)) {
            out.damageVehicle = reinterpret_cast<uint8_t*>(dmg);
        }
    }

    uintptr_t eng = *reinterpret_cast<const uintptr_t*>(sim + 0xD4);
    if (IsValidPtr(eng)) {
        out.engine = reinterpret_cast<uint8_t*>(eng);
    }

    uintptr_t inp = *reinterpret_cast<const uintptr_t*>(sim + 0xC8);
    if (IsValidPtr(inp)) {
        out.iInput       = reinterpret_cast<uint8_t*>(inp);
        out.iInputPlayer = reinterpret_cast<uint8_t*>(inp + 0x19F4);
    }

    return out.volatileState != nullptr;
}

} // namespace OpenBB::Game
