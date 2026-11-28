using System.IO;
using System.Runtime.InteropServices;
using OpenBB.Native;

namespace OpenBB.Tape;

public static unsafe class PstasSerializer
{
    private const uint FileMagic   = 0x53415450; // "PTAS"
    private const uint FileVersion = 1;

    public static void Save(string path, SharedControlBlock* shm)
    {
        using var fs = File.Create(path);
        using var bw = new BinaryWriter(fs);

        uint tickCount = Math.Min(shm->RecordedTickCount, (uint)SharedControlBlock.MaxTapeTicks);

        bw.Write(FileMagic);
        bw.Write(FileVersion);
        bw.Write((uint)shm->ClockMode);
        bw.Write(shm->PrngSeedInit);
        bw.Write(shm->HasRaceLoadAnchor);
        bw.Write(shm->CalibratedRestartDelay);
        bw.Write(shm->RaceLoadUnfrzClockBits);
        bw.Write(shm->ActivePauseAnchorBits);
        bw.Write(shm->RefFinishTick);
        bw.Write(shm->EndedManual);
        bw.Write(tickCount);

        // Write full 8-block v13 snapshot (6972 bytes)
        int snapSize = sizeof(RaceStateSnapshot);
        var snapBytes = new byte[snapSize];
        Marshal.Copy((IntPtr)(&shm->InitialSnapshot), snapBytes, 0, snapSize);
        bw.Write(snapSize);
        bw.Write(snapBytes);

        // Write reference checkpoint hashes
        uint cpCount = Math.Min(shm->RecCheckpointCount, (uint)SharedControlBlock.MaxHashCps);
        bw.Write(cpCount);
        var cpBytes = new byte[cpCount * sizeof(HashCheckpoint)];
        if (cpBytes.Length > 0)
        {
            Marshal.Copy((IntPtr)shm->RecCheckpointsRaw, cpBytes, 0, cpBytes.Length);
            bw.Write(cpBytes);
        }

        // RLE-compress 72-byte InputFrame array
        int frameSize = sizeof(InputFrame);
        var curBuf = new byte[frameSize];
        var nextBuf = new byte[frameSize];

        uint i = 0;
        while (i < tickCount)
        {
            Marshal.Copy((IntPtr)(shm->TapeRaw + i * frameSize), curBuf, 0, frameSize);
            ushort run = 1;
            while (i + run < tickCount && run < ushort.MaxValue)
            {
                Marshal.Copy((IntPtr)(shm->TapeRaw + (i + run) * frameSize), nextBuf, 0, frameSize);
                if (!curBuf.AsSpan().SequenceEqual(nextBuf)) break;
                run++;
            }
            bw.Write(run);
            bw.Write(curBuf);
            i += run;
        }
    }

    public static uint Load(string path, SharedControlBlock* shm)
    {
        using var fs = File.OpenRead(path);
        using var br = new BinaryReader(fs);

        uint magic = br.ReadUInt32();
        uint ver   = br.ReadUInt32();
        if (magic != FileMagic || ver != FileVersion)
            throw new InvalidDataException($"Unsupported .pstas format (magic=0x{magic:X8}, ver={ver}).");

        shm->ClockMode              = (ClockAnchorMode)br.ReadUInt32();
        shm->PrngSeedInit           = br.ReadUInt32();
        shm->HasRaceLoadAnchor      = br.ReadByte();
        shm->CalibratedRestartDelay = br.ReadUInt16();
        shm->RaceLoadUnfrzClockBits = br.ReadUInt32();
        shm->ActivePauseAnchorBits  = br.ReadUInt32();
        shm->RefFinishTick          = br.ReadUInt32();
        shm->EndedManual            = br.ReadByte();
        shm->StopAtRefTick          = shm->EndedManual;
        uint tickCount              = Math.Min(br.ReadUInt32(), (uint)SharedControlBlock.MaxTapeTicks);

        int snapSize = br.ReadInt32();
        if (snapSize != sizeof(RaceStateSnapshot))
            throw new InvalidDataException($"Snapshot size mismatch ({snapSize} vs {sizeof(RaceStateSnapshot)}).");
        byte[] snapBytes = br.ReadBytes(snapSize);
        Marshal.Copy(snapBytes, 0, (IntPtr)(&shm->InitialSnapshot), snapSize);

        uint cpCount = Math.Min(br.ReadUInt32(), (uint)SharedControlBlock.MaxHashCps);
        shm->RecCheckpointCount = cpCount;
        if (cpCount > 0)
        {
            byte[] cpBytes = br.ReadBytes((int)cpCount * sizeof(HashCheckpoint));
            Marshal.Copy(cpBytes, 0, (IntPtr)shm->RecCheckpointsRaw, cpBytes.Length);
        }

        int frameSize = sizeof(InputFrame);
        uint written = 0;
        while (written < tickCount && fs.Position < fs.Length)
        {
            ushort run = br.ReadUInt16();
            byte[] buf = br.ReadBytes(frameSize);
            for (int k = 0; k < run && written < tickCount; ++k)
            {
                Marshal.Copy(buf, 0, (IntPtr)(shm->TapeRaw + written * frameSize), frameSize);
                written++;
            }
        }

        shm->RecordedTickCount = written;
        return written;
    }
}
