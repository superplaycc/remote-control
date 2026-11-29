using System.Text.Json;

namespace RemoteControl.WinUI;

// Snapshot optional event details into document-independent values before
// passing work to the WinUI dispatcher.
internal readonly record struct FileTransferEventDetails(string Error, string SavePath)
{
    internal static FileTransferEventDetails Snapshot(JsonElement root) => new(
        ReadString(root, "error", "未知错误"),
        ReadString(root, "path", @"远端 Downloads\RemoteControl"));

    private static string ReadString(JsonElement root, string property, string fallback) =>
        root.TryGetProperty(property, out var value) && value.ValueKind == JsonValueKind.String
            ? value.GetString() ?? fallback
            : fallback;
}
