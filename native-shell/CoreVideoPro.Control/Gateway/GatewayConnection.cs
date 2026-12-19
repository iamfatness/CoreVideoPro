using System.Buffers;
using System.Net.WebSockets;
using System.Text;

namespace CoreVideoPro.Control.Gateway;

/// <summary>One open link to the gateway. Text frames only. Exists so the client's reconnect,
/// back-pressure and redaction logic is testable without a network.</summary>
public interface IGatewayConnection : IAsyncDisposable
{
    Task SendTextAsync(ReadOnlyMemory<byte> utf8, CancellationToken cancellationToken);

    /// <summary>The next complete text message, or null when the peer closed the link.
    /// Throws <see cref="InvalidDataException"/> for a message over <paramref name="maxBytes"/>.</summary>
    Task<string?> ReceiveTextAsync(int maxBytes, CancellationToken cancellationToken);

    /// <summary>Why the peer closed, when it said (close status + description).</summary>
    string? CloseReason { get; }

    Task CloseAsync(CancellationToken cancellationToken);

    void Abort();
}

public interface IGatewayConnectionFactory
{
    Task<IGatewayConnection> ConnectAsync(Uri uri, TimeSpan heartbeat, CancellationToken cancellationToken);
}

/// <summary><see cref="ClientWebSocket"/> link. The heartbeat is the WebSocket ping: every
/// <c>heartbeat</c> the client sends a PING and aborts the link if no PONG arrives within the same
/// interval, so a dead uplink is noticed even when nothing else is being sent.</summary>
public sealed class ClientWebSocketConnectionFactory : IGatewayConnectionFactory
{
    public async Task<IGatewayConnection> ConnectAsync(Uri uri, TimeSpan heartbeat, CancellationToken cancellationToken)
    {
        var socket = new ClientWebSocket();
        socket.Options.KeepAliveInterval = heartbeat;
        socket.Options.KeepAliveTimeout = heartbeat;
        socket.Options.SetRequestHeader("User-Agent", "CoreVideoPro-Gateway/0");
        try
        {
            await socket.ConnectAsync(uri, cancellationToken).ConfigureAwait(false);
        }
        catch
        {
            socket.Dispose();
            throw;
        }

        return new ClientWebSocketConnection(socket);
    }
}

internal sealed class ClientWebSocketConnection : IGatewayConnection
{
    private readonly ClientWebSocket _socket;

    public ClientWebSocketConnection(ClientWebSocket socket) => _socket = socket;

    public string? CloseReason =>
        _socket.CloseStatus is { } status ? $"{status}{(string.IsNullOrEmpty(_socket.CloseStatusDescription) ? string.Empty : ": " + _socket.CloseStatusDescription)}" : null;

    public Task SendTextAsync(ReadOnlyMemory<byte> utf8, CancellationToken cancellationToken) =>
        _socket.SendAsync(utf8, WebSocketMessageType.Text, endOfMessage: true, cancellationToken).AsTask();

    public async Task<string?> ReceiveTextAsync(int maxBytes, CancellationToken cancellationToken)
    {
        var buffer = ArrayPool<byte>.Shared.Rent(16 * 1024);
        try
        {
            using var message = new MemoryStream();
            while (true)
            {
                var result = await _socket.ReceiveAsync(buffer.AsMemory(), cancellationToken).ConfigureAwait(false);
                if (result.MessageType == WebSocketMessageType.Close)
                {
                    // Complete the close handshake so the gateway sees a clean close, not a reset.
                    try
                    {
                        using var closeTimeout = new CancellationTokenSource(TimeSpan.FromSeconds(1));
                        await _socket.CloseOutputAsync(WebSocketCloseStatus.NormalClosure, null, closeTimeout.Token).ConfigureAwait(false);
                    }
                    catch
                    {
                        // the link is going away regardless
                    }

                    return null;
                }

                if (message.Length + result.Count > maxBytes)
                {
                    throw new InvalidDataException($"Gateway message larger than {maxBytes} bytes.");
                }

                message.Write(buffer, 0, result.Count);
                if (!result.EndOfMessage) continue;

                if (result.MessageType != WebSocketMessageType.Text)
                {
                    message.SetLength(0);  // binary frames are not part of contract v0
                    continue;
                }

                return Encoding.UTF8.GetString(message.GetBuffer(), 0, (int)message.Length);
            }
        }
        finally
        {
            ArrayPool<byte>.Shared.Return(buffer);
        }
    }

    public async Task CloseAsync(CancellationToken cancellationToken)
    {
        if (_socket.State is WebSocketState.Open or WebSocketState.CloseReceived)
        {
            await _socket.CloseAsync(WebSocketCloseStatus.NormalClosure, "cvp closing", cancellationToken).ConfigureAwait(false);
        }
    }

    public void Abort() => _socket.Abort();

    public ValueTask DisposeAsync()
    {
        _socket.Dispose();
        return ValueTask.CompletedTask;
    }
}
