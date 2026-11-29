using System.Diagnostics;
using System.Runtime.InteropServices;

namespace RemoteControl.WinUI;

internal static class ClientSingleInstance
{
    // The identity belongs to the Windows user, not to an extraction directory.
    // A file lease also covers two sessions of that user and all client copies.
    private static FileStream? _lease;

    internal static bool TryAcquire()
    {
        var directory = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "RelayControl");
        Directory.CreateDirectory(directory);
        try
        {
            _lease = new FileStream(Path.Combine(directory, "client-instance.lock"),
                FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None);
            return true;
        }
        catch (IOException ex) when ((ex.HResult & 0xffff) is 32 or 33)
        {
            using var current = Process.GetCurrentProcess();
            var sessionId = current.SessionId;
            foreach (var process in Process.GetProcessesByName("RemoteControl.WinUI"))
            {
                using (process)
                {
                    if (process.Id == Environment.ProcessId) continue;
                    try
                    {
                        if (process.SessionId != sessionId) continue;
                        var handle = process.MainWindowHandle;
                        if (handle == IntPtr.Zero) continue;
                        if (IsIconic(handle)) ShowWindowAsync(handle, 9);
                        SetForegroundWindow(handle);
                        break;
                    }
                    catch (InvalidOperationException) { }
                    catch (System.ComponentModel.Win32Exception) { }
                }
            }
            return false;
        }
    }

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool IsIconic(IntPtr hwnd);
    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool ShowWindowAsync(IntPtr hwnd, int command);
    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool SetForegroundWindow(IntPtr hwnd);
}
