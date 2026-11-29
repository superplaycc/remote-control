using RemoteControl.WinUI;

static void Check(bool condition, string message)
{
    if (!condition) throw new InvalidOperationException(message);
}

var queue = new InputCommandQueue();
for (var i = 0; i < 10000; i++) Check(queue.TryWrite($"move:{i}", true), "move enqueue");
queue.TryWrite("down");
queue.TryWrite("move:drag1", true);
queue.TryWrite("move:drag2", true);
queue.TryWrite("up");
queue.TryWrite("release_all");
queue.Complete();
Check(!queue.TryWrite("after-complete", true), "completed writer accepted move");
var commands = new List<string>();
await foreach (var command in queue.ReadAllAsync()) commands.Add(command);
Check(commands.SequenceEqual(new[] { "move:9999", "down", "move:drag2", "up", "release_all" }),
    "mouse coalescing or reliable ordering barrier failed");

var live = new InputCommandQueue();
await using (var reader = live.ReadAllAsync().GetAsyncEnumerator())
{
    live.TryWrite("first", true);
    Check(await reader.MoveNextAsync() && reader.Current == "first", "first move read");
    live.TryWrite("second", true);
    live.TryWrite("third", true);
    Check(await reader.MoveNextAsync() && reader.Current == "third", "consumed slot was reused");
    live.Complete();
    Check(!await reader.MoveNextAsync(), "reader completion");
}

using var cancellation = new CancellationTokenSource();
var idle = new InputCommandQueue();
await using (var reader = idle.ReadAllAsync(cancellation.Token).GetAsyncEnumerator())
{
    var pending = reader.MoveNextAsync().AsTask();
    cancellation.Cancel();
    try { await pending; throw new Exception("cancellation was ignored"); }
    catch (OperationCanceledException) { }
}
Console.WriteLine("PASS input queue: 10000 moves coalesced, drag ordering, consumed slot, completion, cancellation");

var bounded = new InputCommandQueue(capacity: 1);
Check(bounded.TryWrite("first"), "first bounded enqueue");
var pendingWrite = bounded.WriteAsync("second").AsTask();
Check(!pendingWrite.IsCompleted, "bounded queue accepted data beyond its capacity");
await using (var reader = bounded.ReadAllAsync().GetAsyncEnumerator())
{
    Check(await reader.MoveNextAsync() && reader.Current == "first", "bounded first read");
    Check(await pendingWrite, "awaited write did not resume after capacity was freed");
    Check(await reader.MoveNextAsync() && reader.Current == "second", "bounded second read");
    bounded.Complete();
    Check(!await reader.MoveNextAsync(), "bounded reader completion");
}
Console.WriteLine("PASS input queue: file data awaits capacity instead of accumulating unbounded memory");
