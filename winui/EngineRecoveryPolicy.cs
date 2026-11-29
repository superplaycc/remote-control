namespace RemoteControl.WinUI;

internal static class EngineRecoveryPolicy
{
    private const int MaxControllerRetries = 6;
    private const int MaxDelaySeconds = 30;

    internal static bool ShouldStopRetrying(bool outgoingController, int attempt) =>
        outgoingController && attempt > MaxControllerRetries;

    internal static int DelaySeconds(int attempt)
    {
        var exponent = Math.Clamp(attempt - 1, 0, 5);
        return Math.Min(MaxDelaySeconds, 1 << exponent);
    }

    internal static int NormalizeAttempt(bool outgoingController, int attempt) =>
        outgoingController ? attempt : Math.Min(attempt, MaxControllerRetries);

    // A host engine may exit as a session is being torn down, before the
    // signaling server releases its device lease. Treat that brief duplicate
    // registration response as transient; real credential/protocol failures
    // remain terminal and are shown to the user.
    internal static bool IsTransientHostRegistrationError(bool outgoingController, string error) =>
        !outgoingController && error == "device_id_in_use_or_capacity";
}
