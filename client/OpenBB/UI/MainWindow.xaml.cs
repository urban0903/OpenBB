using System.Collections.ObjectModel;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Threading;
using Microsoft.Win32;
using OpenBB.Native;
using OpenBB.Tape;

namespace OpenBB.UI;

public sealed class TapeRowVm
{
    public int Tick { get; set; }
    public string IgtText => $"{Tick / 60.0:F3}";
    public float F0 { get; set; }
    public float F1 { get; set; }
    public float F3 { get; set; }
    public float F4 { get; set; }
    public float Hb { get; set; }
    public uint Shift { get; set; }
    public string FlagsHex { get; set; } = "";
}

public partial class MainWindow : Window
{
    private readonly SharedMemoryBridge _shm = new();
    private readonly DispatcherTimer _timer;
    private readonly ObservableCollection<TapeRowVm> _tapeRows = new();
    private OverlayWindow? _overlay;
    private CoreState _lastObservedState = CoreState.Idle;

    // Hotkey edge-detection flags (F5=0x74, F6=0x75, F7=0x76, F8=0x77)
    private bool _prevF5, _prevF6, _prevF7, _prevF8;

    public MainWindow()
    {
        InitializeComponent();
        GridTape.ItemsSource = _tapeRows;

        _shm.OpenOrCreate();
        Log("OpenBB Studio initialized. Shared Memory mapped: " + SharedControlBlock.ShmName);
        Log("Workflow: 1) Launch nfs.exe -> 'Attach & Inject DLL'  2) Load a race (Scenario 2 auto-captures GlobalClock)  3) Record / Replay.");

        _timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(16) };
        _timer.Tick += Timer_Tick;
        _timer.Start();

        Closing += (_, _) =>
        {
            _timer.Stop();
            _overlay?.Close();
            _shm.Dispose();
        };
    }

    private void Log(string msg)
    {
        TxtLog.AppendText($"[{DateTime.Now:HH:mm:ss}] {msg}{Environment.NewLine}");
        TxtLog.ScrollToEnd();
    }

    private static float BitsToFloat(uint bits) => BitConverter.Int32BitsToSingle(unchecked((int)bits));
    private static uint FloatToBits(float f) => unchecked((uint)BitConverter.SingleToInt32Bits(f));

    private void PollGlobalHotkeys()
    {
        bool f5 = (DllInjector.GetAsyncKeyState(0x74) & 0x8000) != 0;
        bool f6 = (DllInjector.GetAsyncKeyState(0x75) & 0x8000) != 0;
        bool f7 = (DllInjector.GetAsyncKeyState(0x76) & 0x8000) != 0;
        bool f8 = (DllInjector.GetAsyncKeyState(0x77) & 0x8000) != 0;

        if (f5 && !_prevF5) BtnPauseSim_Click(this, new RoutedEventArgs());
        if (f6 && !_prevF6) BtnStepTick_Click(this, new RoutedEventArgs());
        if (f7 && !_prevF7) BtnTurbo_Click(this, new RoutedEventArgs());
        if (f8 && !_prevF8) ChkOverlay.IsChecked = !(ChkOverlay.IsChecked == true);

        _prevF5 = f5; _prevF6 = f6; _prevF7 = f7; _prevF8 = f8;
    }

    private unsafe void Timer_Tick(object? sender, EventArgs e)
    {
        PollGlobalHotkeys();

        Process? proc = DllInjector.FindNfsProcess();
        if (proc != null)
        {
            TxtProcStatus.Text = $"nfs.exe: RUNNING (PID {proc.Id})";
            TxtProcStatus.Foreground = new SolidColorBrush(Color.FromRgb(0x3F, 0xB9, 0x50));
        }
        else
        {
            TxtProcStatus.Text = "nfs.exe: NOT FOUND (launch Need for Speed: ProStreet)";
            TxtProcStatus.Foreground = new SolidColorBrush(Color.FromRgb(0xD2, 0x99, 0x22));
        }

        if (!_shm.IsConnected) return;
        SharedControlBlock* b = _shm.Block;

        string quantStr = b->QuantFlag == 0 ? "VANILLA (0)" : $"BYPASS ({b->QuantFlag})";
        TxtCoreStatus.Text =
            $"Core: {(b->HooksInstalled != 0 ? "HOOKED" : "NOT INJECTED")} (hb={b->CoreAliveCounter}) | " +
            $"State: {b->State} | SimState: {b->SimState} | Flag2C: {b->Flag2C} | Quant: {quantStr}";

        if (b->State != _lastObservedState)
        {
            if (b->State == CoreState.DoneRec)
            {
                Log($"RECORD DONE: FinishTick={b->FinishTick} (IGT={b->FinishTick / 60.0:F3}s | RTA={b->RtaSeconds:F3}s) | " +
                    $"UnfrzDelay={b->UnfreezeDelay} | SimTasks={b->SimTasksSaved} | AeroDmg={b->RawDamageLevel}");
            }
            else if (b->State == CoreState.DoneRep)
            {
                string verdict = b->DesyncCount == 0 && b->FinishTick == b->RefFinishTick
                    ? "100% BIT-EXACT!"
                    : $"DESYNC (count={b->DesyncCount}, firstTick={b->FirstDesyncTick})";
                Log($"REPLAY DONE: FinishTick={b->FinishTick} vs Ref={b->RefFinishTick} (RTA={b->RtaSeconds:F3}s) | " +
                    $"SimTasks fixed={b->SimTasksPhaseFixed}/{b->SimTasksMatched} | AeroDmg={b->RawDamageLevel}->{b->TargetDamageLevel} | {verdict}");
            }
            _lastObservedState = b->State;
        }

        float loadClk   = BitsToFloat(b->RaceLoadUnfrzClockBits);
        float pauseClk  = BitsToFloat(b->ActivePauseAnchorBits);
        TxtAnchorInfo.Text = b->HasRaceLoadAnchor != 0
            ? $"LoadAnchor: {loadClk:F6}s (delay={b->CalibratedRestartDelay}t) | PauseAnchor: {pauseClk:F6}s"
            : $"LoadAnchor: waiting for race load | PauseAnchor: {pauseClk:F6}s";

        float vx = b->Vel[0], vy = b->Vel[1], vz = b->Vel[2];
        float speedKmh = MathF.Sqrt(vx * vx + vy * vy + vz * vz) * 3.6f;
        double igt = b->CurrentTick / 60.0;
        double drift = b->RtaSeconds - igt;

        TxtTelMain.Text =
            $"Mode        : {b->State}{(b->SimPaused != 0 ? " [PAUSED / FRAME ADVANCE]" : "")}\n" +
            $"Tick / IGT  : {b->CurrentTick} ({igt:F3} s) | Recorded: {b->RecordedTickCount} ticks\n" +
            $"RTA (QPC)   : {b->RtaSeconds:F3} s (RTA-IGT: {drift:+0.000;-0.000} s)\n" +
            $"GlobalClock : {b->GlobalClock:F6} s | UnfrzDelay: {b->UnfreezeDelay} t\n" +
            $"Position    : ({b->Pos[0]:F4}, {b->Pos[1]:F4}, {b->Pos[2]:F4})\n" +
            $"Speed / RPM : {speedKmh:F2} km/h | {b->Rpm:F1} RPM | Gear: {b->Gear} | NOS: {b->NosActive}\n" +
            $"State Sync  : SimTasks={b->SimTasksMatched} (fixed={b->SimTasksPhaseFixed}) | RB+128 mod4={b->RawRb128 & 3}->{b->TargetRb128 & 3} | AeroDmg={b->RawDamageLevel}->{b->TargetDamageLevel}\n" +
            $"PRNG / Hash : 0x{b->PrngCurrent:X8} | FNV-1a: 0x{b->StateHashFnv1a:X8}";

        BarSteer.Value = Math.Clamp(b->Steer, -1f, 1f);
        LblSteer.Text  = $"{b->Steer:+0.00;-0.00}";
        BarGas.Value   = Math.Clamp(b->Gas, 0f, 1f);
        LblGas.Text    = $"{b->Gas:F2}";
        BarBrake.Value = Math.Clamp(b->Brake, 0f, 1f);
        LblBrake.Text  = $"{b->Brake:F2}";
        BarHb.Value    = Math.Clamp(b->Handbrake, 0f, 1f);
        LblHb.Text     = $"{b->Handbrake:F2}";

        BtnPauseSim.Content = b->SimPaused != 0 ? "Resume (F5)" : "Pause (F5)";
        BtnTurbo.Background = b->FastForwardActive != 0
            ? new SolidColorBrush(Color.FromRgb(0xD2, 0x99, 0x22))
            : new SolidColorBrush(Color.FromRgb(0x25, 0x2C, 0x38));

        if (b->State == CoreState.Replaying || b->State == CoreState.DoneRep)
        {
            if (b->DesyncCount == 0)
            {
                TxtDesyncBanner.Text = $"DETERMINISM STATUS: 100% BIT-EXACT ({b->RepCheckpointCount} checkpoints verified)";
                TxtDesyncBanner.Foreground = new SolidColorBrush(Color.FromRgb(0x3F, 0xB9, 0x50));
            }
            else
            {
                TxtDesyncBanner.Text = $"DETERMINISM STATUS: DESYNC DETECTED! ({b->DesyncCount} diffs, first @ tick {b->FirstDesyncTick})";
                TxtDesyncBanner.Foreground = new SolidColorBrush(Color.FromRgb(0xF8, 0x51, 0x49));
            }
        }
        else
        {
            TxtDesyncBanner.Text = $"DETERMINISM STATUS: {b->State}";
            TxtDesyncBanner.Foreground = new SolidColorBrush(Color.FromRgb(0x8B, 0x94, 0x9E));
        }

        if (_overlay != null && _overlay.IsVisible)
        {
            IntPtr hwnd = proc != null ? proc.MainWindowHandle : IntPtr.Zero;
            _overlay.UpdateHud(
                b->SimPaused != 0 ? $"{b->State} [FA]" : b->State.ToString(),
                b->CurrentTick, speedKmh, b->Steer, b->Gas, b->Brake, b->Gear,
                b->DesyncCount, b->RawDamageLevel, b->SimTasksPhaseFixed, hwnd);
        }
    }

    private unsafe void SyncSettingsToShm()
    {
        if (!IsLoaded || !_shm.IsConnected) return;
        SharedControlBlock* b = _shm.Block;
        b->ClockMode            = (ClockAnchorMode)CmbClockMode.SelectedIndex;
        b->EnforceQuantOnReplay = (byte)(ChkQuantReplay.IsChecked == true ? 1 : 0);
        b->BypassQuantOnRecord  = (byte)(ChkBypassRec.IsChecked == true ? 1 : 0);
        b->PauseAtTargetTick    = (byte)(ChkPauseAtTarget.IsChecked == true ? 1 : 0);
        if (uint.TryParse(TxtStopTick.Text, out uint stopTick))
            b->TargetStopTick = stopTick;
        if (float.TryParse(TxtCustomClock.Text, NumberStyles.Float, CultureInfo.InvariantCulture, out float cClk))
            b->CustomGlobalClockBits = FloatToBits(Math.Max(0.25f, cClk));
    }

    private void BtnInject_Click(object sender, RoutedEventArgs e)
    {
        Process? proc = DllInjector.FindNfsProcess();
        if (proc == null) { Log("[ERR] nfs.exe is not running."); return; }

        string dllPath = Path.Combine(AppContext.BaseDirectory, "NFSProStreet.TAScore.dll");
        if (DllInjector.InjectDll(proc.Id, dllPath, out string msg))
            Log("[OK] " + msg);
        else
            Log("[ERR] " + msg);
    }

    private void BtnEject_Click(object sender, RoutedEventArgs e)
    {
        _shm.SendCommand(CoreCommand.RequestUnload);
        Log("[INFO] Sent unload request to NFSProStreet.TAScore.dll.");
    }

    private void BtnArmRec_Click(object sender, RoutedEventArgs e)
    {
        SyncSettingsToShm();
        _shm.SendCommand(CoreCommand.ArmRecord);
        Log("[REC ARMED] Open Pause -> Restart Race (or start directly on fresh race load).");
    }

    private void BtnArmRep_Click(object sender, RoutedEventArgs e)
    {
        SyncSettingsToShm();
        _shm.SendCommand(CoreCommand.ArmReplay);
        Log("[REPLAY ARMED] Open Pause -> Restart Race and release controls.");
    }

    private void BtnManualFinish_Click(object sender, RoutedEventArgs e)
    {
        _shm.SendCommand(CoreCommand.ManualFinish);
        Log("[INFO] Manual finish triggered.");
    }

    private void BtnCancel_Click(object sender, RoutedEventArgs e)
    {
        _shm.SendCommand(CoreCommand.CancelToIdle);
        Log("[INFO] Returned core to IDLE.");
    }

    private void BtnPauseSim_Click(object sender, RoutedEventArgs e)
    {
        _shm.SendCommand(CoreCommand.TogglePauseSim);
    }

    private void BtnStepTick_Click(object sender, RoutedEventArgs e)
    {
        _shm.SendCommand(CoreCommand.StepOneTick);
    }

    private unsafe void BtnTurbo_Click(object sender, RoutedEventArgs e)
    {
        if (!_shm.IsConnected) return;
        _shm.Block->FastForwardActive = (byte)(_shm.Block->FastForwardActive == 0 ? 1 : 0);
    }

    private void BtnResetAnchor_Click(object sender, RoutedEventArgs e)
    {
        _shm.SendCommand(CoreCommand.ResetLoadAnchor);
        Log("[INFO] Race-load GlobalClock anchor reset.");
    }

    private void CmbClockMode_SelectionChanged(object sender, SelectionChangedEventArgs e) => SyncSettingsToShm();
    private void TxtCustomClock_LostFocus(object sender, RoutedEventArgs e) => SyncSettingsToShm();
    private void Options_Changed(object sender, RoutedEventArgs e) => SyncSettingsToShm();

    private void ChkOverlay_Changed(object sender, RoutedEventArgs e)
    {
        if (ChkOverlay.IsChecked == true)
        {
            _overlay ??= new OverlayWindow();
            _overlay.Show();
        }
        else
        {
            _overlay?.Hide();
        }
    }

    private unsafe void BtnSaveTape_Click(object sender, RoutedEventArgs e)
    {
        if (!_shm.IsConnected || _shm.Block->RecordedTickCount == 0)
        {
            Log("[ERR] No recorded tape in memory to save.");
            return;
        }
        var dlg = new SaveFileDialog { Filter = "ProStreet TAS Tape (*.pstas)|*.pstas", DefaultExt = ".pstas" };
        if (dlg.ShowDialog() == true)
        {
            PstasSerializer.Save(dlg.FileName, _shm.Block);
            Log($"[OK] Saved tape ({_shm.Block->RecordedTickCount} ticks) -> {dlg.FileName}");
        }
    }

    private unsafe void BtnLoadTape_Click(object sender, RoutedEventArgs e)
    {
        if (!_shm.IsConnected) return;
        var dlg = new OpenFileDialog { Filter = "ProStreet TAS Tape (*.pstas)|*.pstas" };
        if (dlg.ShowDialog() == true)
        {
            uint ticks = PstasSerializer.Load(dlg.FileName, _shm.Block);
            Log($"[OK] Loaded tape ({ticks} ticks, RefFinish={_shm.Block->RefFinishTick}) <- {dlg.FileName}");
            BtnRefreshTape_Click(sender, e);
        }
    }

    private unsafe void BtnRefreshTape_Click(object sender, RoutedEventArgs e)
    {
        if (!_shm.IsConnected) return;
        _tapeRows.Clear();
        int count = (int)Math.Min(_shm.Block->RecordedTickCount, (uint)SharedControlBlock.MaxTapeTicks);
        for (int t = 0; t < count; ++t)
        {
            InputFrame* f = _shm.GetTapeFramePtr(t);
            _tapeRows.Add(new TapeRowVm
            {
                Tick     = t,
                F0       = BitsToFloat(f->PlayerFields[0]),
                F1       = BitsToFloat(f->PlayerFields[1]),
                F3       = BitsToFloat(f->PlayerFields[3]),
                F4       = BitsToFloat(f->PlayerFields[4]),
                Hb       = BitsToFloat(f->IInput1854),
                Shift    = f->Stack44Shift,
                FlagsHex = $"{f->Stack3C:X2} {f->Edi30:X2} {f->Edi6C:X2} {f->Edi6D:X2}",
            });
        }
        TxtTapeSummary.Text = $"Frames: {count} ({count / 60.0:F2} s)";
    }

    private unsafe void BtnApplyTape_Click(object sender, RoutedEventArgs e)
    {
        if (!_shm.IsConnected) return;
        foreach (var row in _tapeRows)
        {
            InputFrame* f = _shm.GetTapeFramePtr(row.Tick);
            if (f == null) continue;
            f->PlayerFields[0] = FloatToBits(row.F0);
            f->PlayerFields[1] = FloatToBits(row.F1);
            f->PlayerFields[3] = FloatToBits(row.F3);
            f->PlayerFields[4] = FloatToBits(row.F4);
            f->IInput1854      = FloatToBits(row.Hb);
            f->Stack44Shift    = row.Shift;
        }
        Log($"[OK] Applied {_tapeRows.Count} edited frames back into Shared Memory.");
    }

    private unsafe void BtnRollbackSelected_Click(object sender, RoutedEventArgs e)
    {
        if (!_shm.IsConnected || GridTape.SelectedItem is not TapeRowVm row)
        {
            Log("[ERR] Select a target tick in the table first.");
            return;
        }
        TxtStopTick.Text = row.Tick.ToString();
        ChkPauseAtTarget.IsChecked = true;
        SyncSettingsToShm();
        _shm.Block->FastForwardActive = 1;
        _shm.SendCommand(CoreCommand.ArmReplay);
        Log($"[ROLLBACK ARMED] Restart race -> Fast-Forward to tick {row.Tick} ({row.IgtText}s) and auto-pause in Frame Advance.");
    }
}
