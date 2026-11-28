using System.Windows;
using System.Windows.Interop;
using System.Windows.Media;
using OpenBB.Native;

namespace OpenBB.UI;

public partial class OverlayWindow : Window
{
    private const int GWL_EXSTYLE       = -20;
    private const int WS_EX_TRANSPARENT = 0x00000020;
    private const int WS_EX_TOOLWINDOW  = 0x00000080;
    private const int WS_EX_NOACTIVATE  = 0x08000000;

    public OverlayWindow()
    {
        InitializeComponent();
        SourceInitialized += (_, _) =>
        {
            IntPtr hwnd = new WindowInteropHelper(this).Handle;
            int ex = DllInjector.GetWindowLong(hwnd, GWL_EXSTYLE);
            DllInjector.SetWindowLong(hwnd, GWL_EXSTYLE, ex | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE);
        };
    }

    public void UpdateHud(string mode, uint tick, float speedKmh, float steer, float gas, float brake,
                          int gear, uint desyncs, uint dmgLvl, uint taskFixed, IntPtr gameHwnd)
    {
        if (gameHwnd != IntPtr.Zero && DllInjector.GetWindowRect(gameHwnd, out var rect))
        {
            Left = rect.Left + 16;
            Top  = rect.Top + 42;
        }

        TxtHeader.Text = $"OpenBB | {mode}";
        TxtTiming.Text = $"Tick: {tick,5} | IGT: {tick / 60.0:F3}s | {speedKmh,5:F1} km/h";
        TxtInputs.Text = $"Str:{steer,+6:F2} | Gas:{gas,4:F2} | Brk:{brake,4:F2} | G:{gear}";
        TxtStatus.Text = desyncs == 0
            ? $"SYNC: BIT-EXACT | Dmg:{dmgLvl} | TasksFix:{taskFixed}"
            : $"DESYNC DETECTED ({desyncs}) | Dmg:{dmgLvl}";
        TxtStatus.Foreground = desyncs == 0
            ? new SolidColorBrush(Color.FromRgb(0x3F, 0xB9, 0x50))
            : new SolidColorBrush(Color.FromRgb(0xF8, 0x51, 0x49));
    }
}
