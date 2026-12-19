using System.Collections.Concurrent;
using System.Text;
using System.Threading.Channels;
using CoreVideoPro.Control.Gateway;

namespace CoreVideoPro.Control.Tests;

/// <summary>In-memory gateway link: the test plays the Durable Object.</summary>
internal sealed class FakeGatewayConnection : IGatewayConnection
{
    private readonly Channel<string?> _inbound = Channel.CreateUnbounded<string?>();
    private readonly CancellationTokenSource _aborted = new();

    public BlockingCollection<string> Sent { get; } = new();

    /// <summary>When set, every send waits for this gate (a stuck uplink).</summary>
    public SemaphoreSlim? SendGate { get; set; }

    /// <summary>Set once a send is waiting on <see cref="SendGate"/>.</summary>
    public TaskCompletionSource SendBlocked { get; } = new(TaskCreationOptions.RunContinuationsAsynchronously);

    public bool Aborted => _aborted.IsCancellationRequested;

    public string? CloseReason { get; set; }

    public void Deliver(string message) => _inbound.Writer.TryWrite(message);

    public void CloseFromServer(string reason = "NormalClosure")
    {
        CloseReason = reason;
        _inbound.Writer.TryWrite(null);
    }

    public async Task SendTextAsync(ReadOnlyMemory<byte> utf8, CancellationToken cancellationToken)
    {
        if (SendGate is { } gate)
        {
            SendBlocked.TrySetResult();
            using var linked = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken, _aborted.Token);
            await gate.WaitAsync(linked.Token).ConfigureAwait(false);
        }

        _aborted.Token.ThrowIfCancellationRequested();
        Sent.Add(Encoding.UTF8.GetString(utf8.Span));
    }

    public async Task<string?> ReceiveTextAsync(int maxBytes, CancellationToken cancellationToken)
    {
        using var linked = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken, _aborted.Token);
        return await _inbound.Reader.ReadAsync(linked.Token).ConfigureAwait(false);
    }

    public Task CloseAsync(CancellationToken cancellationToken) => Task.CompletedTask;

    public void Abort() => _aborted.Cancel();

    public ValueTask DisposeAsync() => ValueTask.CompletedTask;

    /// <summary>Next sent frame, or fails the test after <paramref name="timeoutMs"/>.</summary>
    public string Next(int timeoutMs = 5000)
    {
        if (!Sent.TryTake(out var frame, timeoutMs))
        {
            throw new TimeoutException("No frame sent to the fake gateway within " + timeoutMs + " ms.");
        }

        return frame;
    }
}

/// <summary>Hands out queued outcomes: a connection, or an exception to throw.</summary>
internal sealed class FakeGatewayConnectionFactory : IGatewayConnectionFactory
{
    private readonly BlockingCollection<Func<IGatewayConnection>> _outcomes = new();

    public ConcurrentQueue<Uri> Dialled { get; } = new();

    public ConcurrentQueue<string> Authorizations { get; } = new();

    public void Succeed(FakeGatewayConnection connection) => _outcomes.Add(() => connection);

    public void Fail(Exception error) => _outcomes.Add(() => throw error);

    public async Task<IGatewayConnection> ConnectAsync(Uri uri, string authorization, TimeSpan heartbeat, CancellationToken cancellationToken)
    {
        Dialled.Enqueue(uri);
        Authorizations.Enqueue(authorization);
        var outcome = await Task.Run(() => _outcomes.Take(cancellationToken), cancellationToken).ConfigureAwait(false);
        return outcome();
    }
}

internal sealed class FakeMeterSource : IGatewayMeterSource
{
    public event EventHandler<string>? Meters;

    public void Raise(string json) => Meters?.Invoke(this, json);
}
