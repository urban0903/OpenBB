#pragma once
#include <cstdint>

namespace OpenBB {

constexpr uint32_t SHM_MAGIC       = 0x42425053; // "SPBB"
constexpr uint32_t SHM_VERSION     = 1;
constexpr uint32_t MAX_TAPE_TICKS  = 36000;      // 10 minutes @ 60 Hz
constexpr uint32_t MAX_SIM_TASKS   = 128;        // Typically 20..21 active tasks
constexpr uint32_t MAX_HASH_CPS    = 640;        // Checkpoint hashes for desync monitor
constexpr uint32_t DEFAULT_PRNG    = 0x12345678;

constexpr const wchar_t* SHM_NAME  = L"Local\\OpenBB_NFSPS_Shm_v1";

enum class CoreCommand : uint32_t {
    None            = 0,
    ArmRecord       = 1,
    ArmReplay       = 2,
    ManualFinish    = 3,
    CancelToIdle    = 4,
    TogglePauseSim  = 5,
    StepOneTick     = 6,
    RequestUnload   = 7,
    ResetLoadAnchor = 8,
};

enum class ClockAnchorMode : uint32_t {
    RaceLoadAuto    = 0, // Scenario 2 capture on race load -> reused on Pause->Restart
    CurrentPause    = 1, // Scenario 1 capture of current GlobalClock in Pause
    Custom          = 2, // Manual customGlobalClockBits
};

enum class CoreState : uint32_t {
    Idle            = 0,
    ArmedRec        = 1,
    WaitFreezeRec   = 2,
    WaitUnfreezeRec = 3,
    Recording       = 4,
    DoneRec         = 5,
    ArmedRep        = 6,
    WaitFreezeRep   = 7,
    WaitUnfreezeRep = 8,
    Replaying       = 9,
    DoneRep         = 10,
};

#pragma pack(push, 1)

// Exact 72-byte raw input vector captured/injected at 0x0041B3D0 (AIVehicleHuman::UpdateInputs)
struct InputFrame {
    uint32_t playerFields[13]; // IInputPlayer: +24,+28,+2C,+34,+38,+40,+44,+48,+4C,+50,+54,+58,+5C
    uint32_t iInput1854;       // IInput +0x1854
    uint32_t iInput1858;       // IInput +0x1858
    uint32_t stack64;          // [gameEsp + 0x40]
    uint32_t stack44Shift;     // [gameEsp + 0x20] gear shift command
    uint8_t  stack3C;          // [gameEsp + 0x18]
    uint8_t  edi30;            // [edi + 0x30]
    uint8_t  edi6C;            // [edi + 0x6C]
    uint8_t  edi6D;            // [edi + 0x6D]
};
static_assert(sizeof(InputFrame) == 72, "InputFrame must be exactly 72 bytes");

struct SimTaskEntry {
    uint32_t handle;           // [node + 0x20] HSIMTASK
    uint32_t phase;            // 0..17
    uint32_t target;           // [node + 0x04] ITaskable*
    uint32_t rate;             // [node + 0x00] float (0.5f = 30Hz, 1.0f = 60Hz)
    uint32_t accum;            // [node + 0x08] float phase accumulator
    uint32_t extra1C;          // [node + 0x1C]
    uint32_t flags;            // [node + 0x18]
};
static_assert(sizeof(SimTaskEntry) == 28, "SimTaskEntry must be exactly 28 bytes");

struct HashCheckpoint {
    uint32_t tick;
    uint32_t hashFnv1a;
    float    pos[3];
};
static_assert(sizeof(HashCheckpoint) == 20, "HashCheckpoint must be exactly 20 bytes");

// Complete 8-block v13 bit-exact state snapshot at t = 0 (6972 bytes, zero pointers)
struct RaceStateSnapshot {
    uint32_t volatileState[44];      // Block 1: VolatileState +0x00..+0xAF (0xB0 B)
    uint32_t rb128;                  // Block 2a: IRigidBody +0x128 (mod4 counter)
    uint32_t rbInvInertiaWorld[12];  // Block 2b: IRigidBody +0x44..+0x70 (3x4 floats)
    uint32_t simableFields[3];       // Block 3: ISimable +0x110, +0x11C, +0x124
    uint32_t damageLevel;            // Block 4a: DamageVehicle +0x4C (via 0x00474DC0)
    uint32_t damageFilters[37];      // Block 4b: +0x74..+0xF4 (33) + +0x110..+0x11C (4)
    uint32_t chassisCore[91];        // Block 5a: 88 v10..v12 fields + (+0x4C, +0x50, +0x17C)
    uint32_t chassisSusp[71];        // Block 5b: IChassis +0x580..+0x698
    uint32_t chassisWheels[176];     // Block 5c: 4 wheels * 44 dw (skips +0C,+38,+9C,+A0)
    uint32_t chassisArrays[384];     // Block 5d: IChassis +0x9BC..+0xFB8
    uint32_t engineFields[13];       // Block 6: IEngine (13 fields)
    uint32_t aivhFields[13];         // Block 7: AIVehicleHuman (5 IInputPlayer + 8 IInput)
    uint32_t simTaskCount;           // Block 8: Sim::Task scheduler phases 0..17
    SimTaskEntry simTasks[MAX_SIM_TASKS];
};
static_assert(sizeof(RaceStateSnapshot) == 6972, "RaceStateSnapshot must be exactly 6972 bytes");

struct SharedControlBlock {
    // Header & Command Handshake
    uint32_t magic;
    uint32_t version;
    uint32_t coreAliveCounter;
    uint32_t cmdSeq;
    uint32_t cmdAckSeq;
    CoreCommand command;
    uint32_t hooksInstalled;
    uint32_t lastErrorCode;          // 0 = OK, 1 = SigMismatch, 2 = HookFail

    // Run Configuration (written by OpenBB.exe)
    ClockAnchorMode clockMode;
    uint32_t customGlobalClockBits;  // float32 raw bits for Custom mode
    uint32_t prngSeedInit;           // Default 0x12345678
    uint8_t  enforceQuantOnReplay;   // 1 => [0x00ABAED8] = 0 on Replay
    uint8_t  bypassQuantOnRecord;    // 1 => [0x00ABAED8] = 1 on Record
    uint8_t  fastForwardActive;      // 1 => bypass quant during Fast-Forward
    uint8_t  pauseAtTargetTick;      // 1 => auto-pause into Frame Advance at targetStopTick
    uint32_t targetStopTick;         // 0 = run until finish line; >0 = stop/pause at tick
    uint32_t refFinishTick;          // Reference finish tick from Run #1
    uint8_t  stopAtRefTick;          // 1 => stop Replay at refFinishTick (manual finish)
    uint8_t  reservedCfg[3];

    // Dynamic GlobalClock Anchor (Scenario 2 -> reused on Scenario 1 Pause->Restart)
    uint8_t  hasRaceLoadAnchor;      // 1 = natural race-load Unfreeze clock captured
    uint8_t  simPaused;              // 1 = Frame Advance physics freeze active
    uint16_t calibratedRestartDelay; // Default 42, calibrated on Pause->Restart
    uint32_t raceLoadUnfrzClockBits; // Natural GlobalClock captured on 1st Unfreeze
    uint32_t activePauseAnchorBits;  // Target GlobalClock applied during Pause before Restart
    uint32_t unfreezeClockBits;      // Actual GlobalClock observed at t = 0 of current run

    // Live Telemetry (written by NFSProStreet.TAScore.dll every frame/tick)
    uint32_t telemetrySeq;
    CoreState state;
    int32_t  simState;               // [SimObj + 0x24] (3=Race, 4=Pause)
    uint32_t flag2C;                 // [SimObj + 0x2C] (1=Finish/Post-race)
    uint32_t quantFlag;              // [0x00ABAED8] (0=Vanilla Quant, 1=Bypass)
    uint32_t currentTick;
    uint32_t recordedTickCount;
    uint32_t finishTick;
    uint32_t unfreezeDelay;
    uint32_t inputHookHits;
    uint32_t shiftCount;
    uint32_t simTasksSaved;
    uint32_t simTasksMatched;
    uint32_t simTasksPhaseFixed;
    uint32_t rawRb128;
    uint32_t targetRb128;
    uint32_t rawDamageLevel;
    uint32_t targetDamageLevel;
    uint32_t stateHashFnv1a;         // FNV-1a of Pos+Vel+W+Q+RPM
    uint32_t prngCurrent;
    uint32_t desyncCount;            // Number of checkpoint hash mismatches in Replay
    uint32_t firstDesyncTick;        // 0xFFFFFFFF if no desync
    float    globalClock;
    float    pos[3];
    float    vel[3];
    float    angVel[3];
    float    quat[4];
    float    rpm;
    int32_t  gear;
    float    steer;
    float    gas;
    float    brake;
    float    handbrake;
    float    clutch;
    uint8_t  nosActive;
    uint8_t  endedManual;
    uint8_t  seenPause;
    uint8_t  reservedTel;
    double   rtaSeconds;             // Measured via QueryPerformanceCounter inside hook

    // Checkpoint hashes for live desync detection
    uint32_t recCheckpointCount;
    uint32_t repCheckpointCount;
    HashCheckpoint recCheckpoints[MAX_HASH_CPS];
    HashCheckpoint repCheckpoints[MAX_HASH_CPS];

    // t = 0 deterministic state snapshot & 10-minute input tape
    RaceStateSnapshot initialSnapshot;
    InputFrame tape[MAX_TAPE_TICKS];
};

#pragma pack(pop)

} // namespace OpenBB
