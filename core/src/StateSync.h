#pragma once
#include "SharedMemory.h"
#include "GameAddresses.h"

namespace OpenBB {

uint32_t FloatToBits(float f) noexcept;
float    BitsToFloat(uint32_t b) noexcept;

// Optimized single-step PRNG replicated across all 3 engine generators
uint32_t StepDeterministicPrng(uint32_t currentSeed) noexcept;
void     WritePrngTriplet(uint32_t seed) noexcept;

// Fast FNV-1a hash over Pos(12) + Vel(12) + AngVel(12) + Quat(16) + RPM(4) + Gear(4)
uint32_t ComputePhysicsHash(const Game::PlayerPointers& ptrs) noexcept;

// Full 8-block v13 state capture and bit-exact restore at t = 0
void CaptureRaceState(const Game::PlayerPointers& ptrs, SharedControlBlock* shm) noexcept;
void RestoreRaceState(const Game::PlayerPointers& ptrs, SharedControlBlock* shm) noexcept;

// Fill live telemetry fields in SharedControlBlock
void UpdateTelemetry(const Game::PlayerPointers& ptrs, SharedControlBlock* shm) noexcept;

} // namespace OpenBB
