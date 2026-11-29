using System.Runtime.CompilerServices;
using System.Threading.Channels;

namespace RemoteControl.WinUI;

// Consecutive mouse moves share a slot. Reliable commands are ordering barriers:
// a later position must never overtake a button, key, or release command.
internal sealed class InputCommandQueue
{
    private sealed class Command(string json) { public string Json = json; }
    private readonly object _gate = new();
    private readonly Channel<Command> _commands;
    private Command? _pendingMove;
    private bool _completed;

    public InputCommandQueue(int capacity = 32)
    {
        if (capacity < 1) throw new ArgumentOutOfRangeException(nameof(capacity));
        _commands = Channel.CreateBounded<Command>(new BoundedChannelOptions(capacity)
        {
            SingleReader = true,
            SingleWriter = false,
            FullMode = BoundedChannelFullMode.Wait
        });
    }

    public bool TryWrite(string json, bool coalesceMove = false)
    {
        lock (_gate)
        {
            if (_completed) return false;
            if (coalesceMove && _pendingMove is { } previous)
            {
                previous.Json = json;
                return true;
            }
            var command = new Command(json);
            _pendingMove = coalesceMove ? command : null;
            return _commands.Writer.TryWrite(command);
        }
    }

    // File chunks use an awaitable write so the file reader naturally slows
    // down when the engine/SCTP send queue is backpressured. This bounds memory
    // independently of the selected file size.
    public async ValueTask<bool> WriteAsync(string json, CancellationToken cancellation = default)
    {
        lock (_gate)
        {
            if (_completed) return false;
        }
        try
        {
            await _commands.Writer.WriteAsync(new Command(json), cancellation).ConfigureAwait(false);
            return true;
        }
        catch (ChannelClosedException) { return false; }
    }

    public void Complete()
    {
        lock (_gate)
        {
            _completed = true;
            _pendingMove = null;
            _commands.Writer.TryComplete();
        }
    }

    public async IAsyncEnumerable<string> ReadAllAsync(
        [EnumeratorCancellation] CancellationToken cancellation = default)
    {
        await foreach (var command in _commands.Reader.ReadAllAsync(cancellation).ConfigureAwait(false))
        {
            string json;
            lock (_gate)
            {
                if (ReferenceEquals(_pendingMove, command)) _pendingMove = null;
                json = command.Json;
            }
            yield return json;
        }
    }
}
