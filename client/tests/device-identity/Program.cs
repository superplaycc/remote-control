using System.Collections.Concurrent;
using System.Diagnostics;
using RemoteControl.WinUI;
using System.Security.Cryptography;
using System.Runtime.Versioning;
using System.Security.AccessControl;
using System.Security.Principal;

[assembly: SupportedOSPlatform("windows")]

if (args.Length == 2 && args[0] == "--child")
{
    var identity = DeviceIdentity.GetOrCreateCredentials(args[1]);
    Console.WriteLine(identity.DeviceId + "|" + Convert.ToHexString(SHA256.HashData(System.Text.Encoding.UTF8.GetBytes(identity.AccessPassword))) + "|" + ValidPassword(identity.AccessPassword));
    return;
}

static bool Valid(string id) => id.Length == 6 && id[0] is >= '1' and <= '9' && id.All(c => c is >= '0' and <= '9');
static void Check(bool success, string message) { if (!success) throw new Exception(message); }
static bool ValidPassword(string password) => password.Length == 8 && password.All(c => c is >= '0' and <= '9');
var root = Path.Combine(Path.GetTempPath(), "relay-numeric-id-tests-" + Guid.NewGuid().ToString("N"));
Directory.CreateDirectory(root);
try
{
    foreach (var migrate in new[] { false, true })
    {
        var directory = Path.Combine(root, migrate ? "migration" : "new");
        Directory.CreateDirectory(directory);
        var file = Path.Combine(directory, "device-id.txt");
        if (migrate) File.WriteAllText(file, "rc-" + Guid.NewGuid().ToString("N"));
        var ids = new ConcurrentBag<string>();
        Parallel.For(0, 64, _ => ids.Add(DeviceIdentity.GetOrCreate(directory)));
        Check(ids.All(Valid) && ids.Distinct().Count() == 1, "Concurrent allocation/migration diverged");
        Check(DeviceIdentity.GetOrCreate(directory) == ids.First(), "Restart changed numeric ID");
        var credentials = new ConcurrentBag<DeviceIdentity.Credentials>();
        Parallel.For(0, 64, _ => credentials.Add(DeviceIdentity.GetOrCreateCredentials(directory)));
        Check(credentials.All(c => c.DeviceId == ids.First() && ValidPassword(c.AccessPassword)) && credentials.Select(c => c.AccessPassword).Distinct().Count() == 1, "Concurrent credentials diverged");
        var persisted = DeviceIdentity.GetOrCreateCredentials(directory);
        Check(persisted.AccessPassword == credentials.First().AccessPassword, "Password persistence failed");
        Check(File.ReadAllText(Path.Combine(directory, "device-password.txt")) == persisted.AccessPassword, "Password file differs");
        var acl = new FileInfo(Path.Combine(directory, "device-password.txt")).GetAccessControl();
        var rules = acl.GetAccessRules(includeExplicit: true, includeInherited: true, typeof(SecurityIdentifier));
        using var currentUser = WindowsIdentity.GetCurrent();
        Check(acl.AreAccessRulesProtected && rules.Count == 1 && rules[0] is FileSystemAccessRule rule &&
            rule.AccessControlType == AccessControlType.Allow && rule.IdentityReference == currentUser.User, "Password ACL is not current-user-only");
        Check(Directory.GetFiles(directory, "*.tmp").Length == 0, "Temporary file leaked");
    }
    foreach (var migrate in new[] { false, true })
    {
        var directory = Path.Combine(root, migrate ? "migration-processes" : "new-processes");
        Directory.CreateDirectory(directory);
        if (migrate) File.WriteAllText(Path.Combine(directory, "device-id.txt"), "rc-" + Guid.NewGuid().ToString("N"));
        var children = Enumerable.Range(0, 12).Select(_ =>
        {
            var start = new ProcessStartInfo(Environment.ProcessPath!) { RedirectStandardOutput = true, RedirectStandardError = true, UseShellExecute = false };
            if (Path.GetFileNameWithoutExtension(Environment.ProcessPath!).Equals("dotnet", StringComparison.OrdinalIgnoreCase))
                start.ArgumentList.Add(typeof(DeviceIdentity).Assembly.Location);
            start.ArgumentList.Add("--child"); start.ArgumentList.Add(directory);
            return Process.Start(start)!;
        }).ToArray();
        var ids = new List<string>();
        foreach (var child in children)
        {
            var id = child.StandardOutput.ReadToEnd().Trim();
            var error = child.StandardError.ReadToEnd();
            Check(child.WaitForExit(15000) && child.ExitCode == 0 && error.Length == 0, "Child allocation failed");
            ids.Add(id); child.Dispose();
        }
        Check(ids.All(v => v.Split('|') is var pair && pair.Length == 3 && Valid(pair[0]) && pair[1].Length == 64 && pair[2] == "True") && ids.Distinct().Count() == 1, "Cross-process credentials diverged");
    }
    var stable = Path.Combine(root, "stable"); Directory.CreateDirectory(stable);
    var stablePath = Path.Combine(stable, "device-id.txt");
    File.WriteAllText(stablePath, "123456");
    Check(DeviceIdentity.GetOrCreate(stable) == "123456", "Existing numeric identity changed");
    var passwordPath = Path.Combine(stable, "device-password.txt");
    var savedPassword = File.ReadAllText(passwordPath);
    Check(ValidPassword(savedPassword) && DeviceIdentity.GetOrCreateCredentials(stable).AccessPassword == savedPassword, "Existing password changed");
    var stableId = DeviceIdentity.GetOrCreate(stable);
    var rotatedPassword = DeviceIdentity.ChangeAccessPassword(stable);
    Check(ValidPassword(rotatedPassword) && rotatedPassword != savedPassword, "Password change did not rotate to a fresh eight-digit value");
    Check(DeviceIdentity.GetOrCreate(stable) == stableId, "Password change altered the device ID");
    Check(File.ReadAllText(passwordPath) == rotatedPassword && DeviceIdentity.GetOrCreateCredentials(stable).AccessPassword == rotatedPassword, "Changed password was not persisted");
    var rotatedAcl = new FileInfo(passwordPath).GetAccessControl();
    var rotatedRules = rotatedAcl.GetAccessRules(includeExplicit: true, includeInherited: true, typeof(SecurityIdentifier));
    using (var currentUser = WindowsIdentity.GetCurrent())
        Check(rotatedAcl.AreAccessRulesProtected && rotatedRules.Count == 1 && rotatedRules[0] is FileSystemAccessRule rule && rule.AccessControlType == AccessControlType.Allow && rule.IdentityReference == currentUser.User, "Rotated password ACL is not current-user-only");
    foreach (var corrupt in new[] { "12345", "012345", "1234567", "abcdef", "１２３４５６", "rc-invalid", "" })
    {
        File.WriteAllText(stablePath, corrupt);
        var rejected = false;
        try { DeviceIdentity.GetOrCreate(stable); } catch (InvalidDataException) { rejected = true; }
        Check(rejected && File.ReadAllText(stablePath) == corrupt, "Corrupt identity silently replaced");
    }
    File.WriteAllText(stablePath, "123456");
    foreach (var corrupt in new[] { "", "1234567", "123456789", "abcdefgh", "1234567A", "１２３４５６７８", "0000000 " })
    {
        File.WriteAllText(passwordPath, corrupt);
        var rejected = false;
        try { DeviceIdentity.GetOrCreateCredentials(stable); } catch (InvalidDataException) { rejected = true; }
        Check(rejected && File.ReadAllText(passwordPath) == corrupt, "Corrupt password silently replaced");
    }
    var legacyPassword = Convert.ToBase64String(RandomNumberGenerator.GetBytes(32)).TrimEnd('=').Replace('+', '-').Replace('/', '_');
    File.WriteAllText(passwordPath, legacyPassword);
    var upgraded = DeviceIdentity.GetOrCreateCredentials(stable);
    Check(upgraded.DeviceId == stableId && ValidPassword(upgraded.AccessPassword) && upgraded.AccessPassword != legacyPassword && File.ReadAllText(passwordPath) == upgraded.AccessPassword, "Legacy password was not upgraded while preserving the device ID");
    var afterUpgradeAcl = new FileInfo(passwordPath).GetAccessControl();
    Check(afterUpgradeAcl.AreAccessRulesProtected, "Migrated password ACL is not protected");
    Console.WriteLine("PASS persistent six-digit ID + random eight-digit password; rotation persistence and ID stability; current-user-only password ACL; concurrent allocation/migration; legacy-password upgrade; corrupt-file rejection; no temporary leaks");
}
finally { Directory.Delete(root, recursive: true); }
