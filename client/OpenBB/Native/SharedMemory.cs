using System.IO.MemoryMappedFiles;
using System.Runtime.InteropServices;

namespace OpenBB.Native;

public enum CoreCommand : uint
{
    None            = 0,
    ArmRecord       = 1,
    ArmReplay       = 2,
    ManualFinish    = 3,
    CancelToIdle    = 4,
    TogglePauseSim  = 5,
    StepOneTick     = 6,
    RequestUnload   = 7,
    ResetLoadAnchor = 8,
}

public enum ClockAnchorMode : uint
{
    RaceLoadAuto = 0,
    CurrentPause = 1,
    Custom       = 2,
}

public enum CoreState : uint
{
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
}

[StructLayout(LayoutKind.Sequential, Pack = 1)]
public unsafe struct InputFrame
{
    public fixed uint PlayerFields[13];
    public uint IInput1854;
    public uint IInput1858;
    public uint Stack64;
    public uint Stack44Shift;
    public byte Stack3C;
    public byte Edi30;
    public byte Edi6C;
    public byte Edi6D;
}

[StructLayout(LayoutKind.Sequential, Pack = 1)]
public struct SimTaskEntry
{
    public uint Handle;
    public uint Phase;
    public uint Target;
    public uint Rate;
    public uint Accum;
    public uint Extra1C;
    public uint Flags;
}

[StructLayout(LayoutKind.Sequential, Pack = 1)]
public unsafe struct HashCheckpoint
{
    public uint Tick;
    public uint HashFnv1a;
    public fixed float Pos[3];
}

[StructLayout(LayoutKind.Sequential, Pack = 1)]
public unsafe struct RaceStateSnapshot
{
    public fixed uint VolatileState[44];
    public uint Rb128;
    public fixed uint RbInvInertiaWorld[12];
    public fixed uint SimableFields[3];
    public uint DamageLevel;
    public fixed uint DamageFilters[37];
    public fixed uint ChassisCore[91];
    public fixed uint ChassisSusp[71];
    public fixed uint ChassisWheels[176];
    public fixed uint ChassisArrays[384];
    public fixed uint EngineFields[13];
    public fixed uint AivhFields[13];
    public uint SimTaskCount;
    public fixed byte SimTasksRaw[128 * 28]; // 128 * sizeof(SimTaskEntry)
}

[StructLayout(LayoutKind.Sequential, Pack = 1)]
public unsafe struct SharedControlBlock
{
    public const uint ShmMagic     = 0x42425053;
    public const uint ShmVersion   = 1;
    public const int  MaxTapeTicks = 36000;
    public const int  MaxSimTasks  = 128;
    public const int  MaxHashCps   = 640;
    public const string ShmName    = "Local\\OpenBB_NFSPS_Shm_v1";

    // Header & Command Handshake
    public uint Magic;
    public uint Version;
    public uint CoreAliveCounter;
    public uint CmdSeq;
    public uint CmdAckSeq;
    public CoreCommand Command;
    public uint HooksInstalled;
    public uint LastErrorCode;

    // Run Configuration
    public ClockAnchorMode ClockMode;
    public uint CustomGlobalClockBits;
    public uint PrngSeedInit;
    public byte EnforceQuantOnReplay;
    public byte BypassQuantOnRecord;
    public byte FastForwardActive;
    public byte PauseAtTargetTick;
    public uint TargetStopTick;
    public uint RefFinishTick;
    public byte StopAtRefTick;
    public fixed byte ReservedCfg[3];

    // Dynamic GlobalClock Anchor
    public byte HasRaceLoadAnchor;
    public byte SimPaused;
    public ushort CalibratedRestartDelay;
    public uint RaceLoadUnfrzClockBits;
    public uint ActivePauseAnchorBits;
    public uint UnfreezeClockBits;

    // Live Telemetry
    public uint TelemetrySeq;
    public CoreState State;
    public int SimState;
    public uint Flag2C;
    public uint QuantFlag;
    public uint CurrentTick;
    public uint RecordedTickCount;
    public uint FinishTick;
    public uint UnfreezeDelay;
    public uint InputHookHits;
    public uint ShiftCount;
    public uint SimTasksSaved;
    public uint SimTasksMatched;
    public uint SimTasksPhaseFixed;
    public uint RawRb128;
    public uint TargetRb128;
    public uint RawDamageLevel;
    public uint TargetDamageLevel;
    public uint StateHashFnv1a;
    public uint PrngCurrent;
    public uint DesyncCount;
    public uint FirstDesyncTick;
    public float GlobalClock;
    public fixed float Pos[3];
    public fixed float Vel[3];
    public fixed float AngVel[3];
    public fixed float Quat[4];
    public float Rpm;
    public int Gear;
    public float Steer;
    public float Gas;
    public float Brake;
    public float Handbrake;
    public float Clutch;
    public byte NosActive;
    public byte EndedManual;
    public byte SeenPause;
    public byte ReservedTel;
    public double RtaSeconds;

    // Checkpoints
    public uint RecCheckpointCount;
    public uint RepCheckpointCount;
    public fixed byte RecCheckpointsRaw[MaxHashCps * 20];
    public fixed byte RepCheckpointsRaw[MaxHashCps * 20];

    // Snapshot & Tape
    public RaceStateSnapshot InitialSnapshot;
    public fixed byte TapeRaw[MaxTapeTicks * 72];
}

public sealed unsafe class SharedMemoryBridge : IDisposable
{
    private MemoryMappedFile? _mmf;
    private MemoryMappedViewAccessor? _accessor;
    private byte* _basePtr;

    public bool IsConnected => _basePtr != null;
    public SharedControlBlock* Block => (SharedControlBlock*)_basePtr;

    public void OpenOrCreate()
    {
        if (IsConnected) return;

        int size = sizeof(SharedControlBlock);
        _mmf = MemoryMappedFile.CreateOrOpen(SharedControlBlock.ShmName, size, MemoryMappedFileAccess.ReadWrite);
        _accessor = _mmf.CreateViewAccessor(0, size, MemoryMappedFileAccess.ReadWrite);
        _accessor.SafeMemoryMappedViewHandle.AcquirePointer(ref _basePtr);

        if (Block->Magic != SharedControlBlock.ShmMagic)
        {
            new Span<byte>(_basePtr, size).Clear();
            Block->Magic = SharedControlBlock.ShmMagic;
            Block->Version = SharedControlBlock.ShmVersion;
            Block->ClockMode = ClockAnchorMode.RaceLoadAuto;
            Block->PrngSeedInit = 0x12345678u;
            Block->EnforceQuantOnReplay = 1;
            Block->CalibratedRestartDelay = 42;
            Block->FirstDesyncTick = 0xFFFFFFFFu;
        }
    }

    public void SendCommand(CoreCommand cmd)
    {
        if (!IsConnected) return;
        Block->Command = cmd;
        Block->CmdSeq++;
    }

    public InputFrame* GetTapeFramePtr(int tick)
    {
        if (!IsConnected || tick < 0 || tick >= SharedControlBlock.MaxTapeTicks) return null;
        return (InputFrame*)(Block->TapeRaw + tick * sizeof(InputFrame));
    }

    public void Dispose()
    {
        if (_accessor != null && _basePtr != null)
        {
            _accessor.SafeMemoryMappedViewHandle.ReleasePointer();
            _basePtr = null;
        }
        _accessor?.Dispose();
        _accessor = null;
        _mmf?.Dispose();
        _mmf = null;
    }
}
