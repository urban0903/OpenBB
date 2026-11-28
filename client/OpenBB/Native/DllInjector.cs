using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;

namespace OpenBB.Native;

public static class DllInjector
{
    private const uint PROCESS_ALL_ACCESS = 0x001F0FFF;
    private const uint MEM_COMMIT         = 0x1000;
    private const uint MEM_RESERVE        = 0x2000;
    private const uint MEM_RELEASE        = 0x8000;
    private const uint PAGE_READWRITE     = 0x04;

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr OpenProcess(uint access, bool inheritHandle, int processId);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr VirtualAllocEx(IntPtr hProcess, IntPtr lpAddress, uint dwSize, uint flAllocationType, uint flProtect);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool VirtualFreeEx(IntPtr hProcess, IntPtr lpAddress, uint dwSize, uint dwFreeType);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool WriteProcessMemory(IntPtr hProcess, IntPtr lpBaseAddress, byte[] lpBuffer, uint nSize, out IntPtr lpNumberOfBytesWritten);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr GetModuleHandleW(string lpModuleName);

    [DllImport("kernel32.dll", CharSet = CharSet.Ansi, SetLastError = true)]
    private static extern IntPtr GetProcAddress(IntPtr hModule, string procName);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr CreateRemoteThread(IntPtr hProcess, IntPtr lpThreadAttributes, uint dwStackSize, IntPtr lpStartAddress, IntPtr lpParameter, uint dwCreationFlags, out uint lpThreadId);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern uint WaitForSingleObject(IntPtr hHandle, uint dwMilliseconds);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool CloseHandle(IntPtr hObject);

    [StructLayout(LayoutKind.Sequential)]
    public struct RECT { public int Left, Top, Right, Bottom; }

    [DllImport("user32.dll")]
    public static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);

    [DllImport("user32.dll")]
    public static extern int GetWindowLong(IntPtr hWnd, int nIndex);

    [DllImport("user32.dll")]
    public static extern int SetWindowLong(IntPtr hWnd, int nIndex, int dwNewLong);

    [DllImport("user32.dll")]
    public static extern short GetAsyncKeyState(int vKey);

    public static Process? FindNfsProcess()
    {
        var procs = Process.GetProcessesByName("nfs");
        return procs.Length > 0 ? procs[0] : null;
    }

    public static bool InjectDll(int pid, string dllPath, out string message)
    {
        string fullPath = Path.GetFullPath(dllPath);
        if (!File.Exists(fullPath))
        {
            message = $"DLL not found: {fullPath}";
            return false;
        }

        IntPtr hProc = OpenProcess(PROCESS_ALL_ACCESS, false, pid);
        if (hProc == IntPtr.Zero)
        {
            message = $"OpenProcess failed (Win32={Marshal.GetLastWin32Error()}). Try running OpenBB as Administrator.";
            return false;
        }

        IntPtr remoteBuf = IntPtr.Zero;
        IntPtr hThread = IntPtr.Zero;
        try
        {
            byte[] pathBytes = Encoding.Unicode.GetBytes(fullPath + "\0");
            remoteBuf = VirtualAllocEx(hProc, IntPtr.Zero, (uint)pathBytes.Length, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            if (remoteBuf == IntPtr.Zero)
            {
                message = $"VirtualAllocEx failed (Win32={Marshal.GetLastWin32Error()}).";
                return false;
            }

            if (!WriteProcessMemory(hProc, remoteBuf, pathBytes, (uint)pathBytes.Length, out _))
            {
                message = $"WriteProcessMemory failed (Win32={Marshal.GetLastWin32Error()}).";
                return false;
            }

            IntPtr hKernel = GetModuleHandleW("kernel32.dll");
            IntPtr pLoadLib = GetProcAddress(hKernel, "LoadLibraryW");
            if (pLoadLib == IntPtr.Zero)
            {
                message = "GetProcAddress(LoadLibraryW) failed.";
                return false;
            }

            hThread = CreateRemoteThread(hProc, IntPtr.Zero, 0, pLoadLib, remoteBuf, 0, out _);
            if (hThread == IntPtr.Zero)
            {
                message = $"CreateRemoteThread failed (Win32={Marshal.GetLastWin32Error()}).";
                return false;
            }

            WaitForSingleObject(hThread, 5000);
            message = $"Injected {Path.GetFileName(fullPath)} into nfs.exe (PID {pid}).";
            return true;
        }
        finally
        {
            if (hThread != IntPtr.Zero) CloseHandle(hThread);
            if (remoteBuf != IntPtr.Zero) VirtualFreeEx(hProc, remoteBuf, 0, MEM_RELEASE);
            CloseHandle(hProc);
        }
    }
}
