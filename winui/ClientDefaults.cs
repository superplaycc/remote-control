using System.Reflection;
using System.Text.Json;

namespace RemoteControl.WinUI;

internal sealed record ClientDefaults(string ServerUrl, string AgentToken)
{
    internal static ClientDefaults Load()
    {
        using var stream = Assembly.GetExecutingAssembly().GetManifestResourceStream(
            "RemoteControl.ClientDefaults.json");
        if (stream is null) return new("wss://myaion.cn:18443/ws", "");
        var defaults = JsonSerializer.Deserialize<ClientDefaults>(stream)
            ?? throw new InvalidDataException("客户端内置配置无效。");
        if (!Uri.TryCreate(defaults.ServerUrl, UriKind.Absolute, out var uri) || uri.Scheme != "wss" ||
            string.IsNullOrWhiteSpace(defaults.AgentToken))
            throw new InvalidDataException("客户端内置配置不完整。");
        return defaults;
    }
}
