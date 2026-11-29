using RemoteControl.WinUI;

static void Check(bool condition, string message)
{
    if (!condition) throw new InvalidOperationException(message);
}

for (var attempt = 1; attempt <= 64; attempt++)
{
    Check(!EngineRecoveryPolicy.ShouldStopRetrying(outgoingController: false, attempt),
        $"host should keep retrying (attempt {attempt})");
}
Check(EngineRecoveryPolicy.ShouldStopRetrying(outgoingController: true, 7),
    "outgoing controller retries should remain bounded");
Check(!EngineRecoveryPolicy.ShouldStopRetrying(outgoingController: true, 6),
    "sixth outgoing controller retry should still run");
var delays = Enumerable.Range(1, 8).Select(EngineRecoveryPolicy.DelaySeconds).ToArray();
Check(delays.SequenceEqual(new[] { 1, 2, 4, 8, 16, 30, 30, 30 }),
    "retry backoff should grow and cap at 30 seconds");
Check(EngineRecoveryPolicy.NormalizeAttempt(outgoingController: false, 99) == 6,
    "host retry counter should remain bounded for status display");
Check(EngineRecoveryPolicy.IsTransientHostRegistrationError(outgoingController: false, "device_id_in_use_or_capacity"),
    "host should retry a short-lived duplicate registration lease");
Check(!EngineRecoveryPolicy.IsTransientHostRegistrationError(outgoingController: false, "registration_failed"),
    "credential failures should remain visible and terminal");
Check(!EngineRecoveryPolicy.IsTransientHostRegistrationError(outgoingController: true, "device_id_in_use_or_capacity"),
    "controller registration conflicts should not be treated as host recovery");
Console.WriteLine("PASS engine recovery policy: host keeps retrying; controller limit and backoff verified");
