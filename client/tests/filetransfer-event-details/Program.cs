using System.Text.Json;
using RemoteControl.WinUI;

static void Check(bool condition, string message)
{
    if (!condition) throw new InvalidOperationException(message);
}

FileTransferEventDetails received;
JsonElement staleElement;
using (var document = JsonDocument.Parse("{\"type\":\"file_offer\",\"error\":\"open_failed\",\"path\":\"C:\\\\Remote\\\\Downloads\"}"))
{
    staleElement = document.RootElement.GetProperty("path");
    received = FileTransferEventDetails.Snapshot(document.RootElement);
}

var disposedElementThrows = false;
try { _ = staleElement.GetString(); }
catch (ObjectDisposedException) { disposedElementThrows = true; }
Check(disposedElementThrows, "the old captured JsonElement pattern must reproduce disposal failure");

// Models a dispatcher callback running only after the parser has disposed its document.
var queuedCallback = () => $"{received.Error}|{received.SavePath}";
Check(queuedCallback() == @"open_failed|C:\Remote\Downloads",
    "file event snapshot must remain valid after JsonDocument disposal");

FileTransferEventDetails defaults;
using (var document = JsonDocument.Parse("{}"))
    defaults = FileTransferEventDetails.Snapshot(document.RootElement);
Check(defaults.Error == "未知错误" && defaults.SavePath == @"远端 Downloads\RemoteControl",
    "missing optional fields should use stable defaults");
Console.WriteLine("PASS file transfer event snapshot survives JsonDocument disposal");
