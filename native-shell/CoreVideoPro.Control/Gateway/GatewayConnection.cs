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
    /// <param name="authorization">The <c>Authorization</c> header value (<c>Bearer &lt;secret&gt;</c>).</param>
    Task<IGatewayConnection> ConnectAsync(Uri uri, string authorization, TimeSpan heartbeat, CancellationToken cancellationToken);
}

/// <summary><see cref="ClientWebSocket"/> link. The heartbeat is the WebSocket ping: every
/// <c>heartbeat</c> the client sends a PING and aborts the link if no PONG arrives within the same
/// interval, so a dead uplink is noticed even when nothing else is being sent.</summary>
public sealed class ClientWebSocketConnectionFactory : IGatewayConnectionFactory
{
    public async Task<IGatewayConnection> ConnectAsync(Uri uri, string authorization, TimeSpan heartbeat, CancellationToken cancellationToken)
    {
        var socket = new ClientWebSocket();
        socket.Options.SetRequestHeader("Authorization", authorization);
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

    public string? CloseReason => _socket.CloseStatus is { } status
        ? GatewayCloseCodes.Describe((int)status, _socket.CloseStatusDescription)
        : null;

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

/// <summary>Readable close reasons for the gateway's close codes (contract v0.1 §6).</summary>
public static class GatewayCloseCodes
{
    /// <summary>The show secret was rotated; this CVP's key is no longer valid.</summary>
    public const int SecretRotated = 4001;

    public static string Describe(int code, string? description)
    {
        var text = code switch
        {
            SecretRotated => "4001 show secret rotated, update COREVIDEO_GATEWAY_KEY",
            1009 => "1009 message too big",
            _ => code.ToString(System.Globalization.CultureInfo.InvariantCulture)
        };

        return string.IsNullOrEmpty(description) ? text : $"{text}: {description}";
    }
}
