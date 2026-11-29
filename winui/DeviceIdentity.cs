using System.Text;
using System.Diagnostics;
using System.Security.Cryptography;
using System.Globalization;
using System.Security.AccessControl;
using System.Security.Principal;
using System.Runtime.Versioning;

namespace RemoteControl.WinUI;

[SupportedOSPlatform("windows")]
internal static class DeviceIdentity
{
    internal sealed record Credentials(string DeviceId, string AccessPassword);

    internal static string GetOrCreate(string? directory = null) => GetOrCreateCredentials(directory).DeviceId;

    internal static Credentials GetOrCreateCredentials(string? directory = null)
    {
        directory ??= Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "RelayControl");
        Directory.CreateDirectory(directory);
        var path = Path.Combine(directory, "device-id.txt");
        // A stable lock file serializes both first allocation and legacy-ID
        // migration across threads, processes and Windows sessions. Never unlink
        // it: removing a lock path could allow two distinct lock-file handles.
        using var identityLock = AcquireLock(Path.Combine(directory, "device-id.lock"));
        string? deviceId = null;
        if (File.Exists(path))
        {
            var existing = File.ReadAllText(path, Encoding.UTF8).Trim();
            if (IsNumericId(existing)) deviceId = existing;
            else if (!IsLegacyId(existing))
                throw new InvalidDataException("已保存的设备 ID 无效，请检查本机 RelayControl/device-id.txt。");
        }
        var passwordPath = Path.Combine(directory, "device-password.txt");
        string? password = null;
        if (File.Exists(passwordPath))
        {
            password = File.ReadAllText(passwordPath, Encoding.UTF8).Trim();
            if (IsLegacyPassword(password))
            {
                password = CreateAccessPassword();
                AtomicWrite(passwordPath, password, secret: true);
            }
            else if (!IsValidPassword(password))
                throw new InvalidDataException("已保存的本机访问密码无效，请检查本机 RelayControl/device-password.txt。");
            RestrictPasswordFile(passwordPath);
        }
        if (password is null)
        {
            password = CreateAccessPassword();
            AtomicWrite(passwordPath, password, secret: true);
        }
        if (deviceId is null)
        {
            deviceId = RandomNumberGenerator.GetInt32(100000, 1000000).ToString(CultureInfo.InvariantCulture);
            AtomicWrite(path, deviceId);
        }
        return new Credentials(deviceId, password);
    }

    internal static string ChangeAccessPassword(string? directory = null)
    {
        directory ??= Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "RelayControl");
        Directory.CreateDirectory(directory);
        using var identityLock = AcquireLock(Path.Combine(directory, "device-id.lock"));
        var passwordPath = Path.Combine(directory, "device-password.txt");
        string? previousPassword = null;
        if (File.Exists(passwordPath))
        {
            previousPassword = File.ReadAllText(passwordPath, Encoding.UTF8).Trim();
            if (!IsValidPassword(previousPassword) && !IsLegacyPassword(previousPassword))
                throw new InvalidDataException("已保存的本机访问密码无效，请检查本机 RelayControl/device-password.txt。");
        }
        string password;
        do { password = CreateAccessPassword(); }
        while (string.Equals(password, previousPassword, StringComparison.Ordinal));
        AtomicWrite(passwordPath, password, secret: true);
        return password;
    }

    private static string CreateAccessPassword() =>
        RandomNumberGenerator.GetInt32(10_000_000, 100_000_000).ToString(CultureInfo.InvariantCulture);

    private static void AtomicWrite(string path, string value, bool secret = false)
    {
        var temporary = Path.Combine(Path.GetDirectoryName(path)!, ".device-" + Guid.NewGuid().ToString("N") + ".tmp");
        try
        {
            File.WriteAllText(temporary, value, new UTF8Encoding(false));
            if (secret) RestrictPasswordFile(temporary);
            File.Move(temporary, path, overwrite: true);
        }
        finally { if (File.Exists(temporary)) File.Delete(temporary); }
    }

    private static void RestrictPasswordFile(string path)
    {
        var security = new FileSecurity();
        using var identity = WindowsIdentity.GetCurrent();
        var user = identity.User ?? throw new UnauthorizedAccessException("无法确定当前 Windows 用户。");
        security.SetOwner(user);
        security.SetAccessRuleProtection(isProtected: true, preserveInheritance: false);
        security.AddAccessRule(new FileSystemAccessRule(user, FileSystemRights.FullControl, AccessControlType.Allow));
        new FileInfo(path).SetAccessControl(security);
    }

    private static bool IsValidPassword(string password) => password.Length == 8 && password.All(c => c is >= '0' and <= '9');

    private static bool IsLegacyPassword(string password)
    {
        if (password.Length is < 22 or > 86 || !password.All(c => char.IsAsciiLetterOrDigit(c) || c is '-' or '_')) return false;
        try
        {
            var bytes = Convert.FromBase64String(password.Replace('-', '+').Replace('_', '/') + new string('=', (4 - password.Length % 4) % 4));
            return bytes.Length is >= 16 and <= 64 &&
                Convert.ToBase64String(bytes).TrimEnd('=').Replace('+', '-').Replace('/', '_') == password;
        }
        catch (FormatException) { return false; }
    }

    private static FileStream AcquireLock(string path)
    {
        var timer = Stopwatch.StartNew();
        while (true)
        {
            try { return new FileStream(path, FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None); }
            catch (IOException ex) when ((ex.HResult & 0xffff) is 32 or 33)
            {
                if (timer.Elapsed >= TimeSpan.FromSeconds(15))
                    throw new IOException("设备 ID 正由其他客户端初始化，请稍后重试。", ex);
                Thread.Sleep(20);
            }
        }
    }

    private static bool IsNumericId(string id) => id.Length == 6 && id[0] is >= '1' and <= '9' &&
        id.All(c => c is >= '0' and <= '9');

    private static bool IsLegacyId(string id) => id.Length == 35 &&
        id.StartsWith("rc-", StringComparison.Ordinal) && Guid.TryParseExact(id[3..], "N", out _);
}
