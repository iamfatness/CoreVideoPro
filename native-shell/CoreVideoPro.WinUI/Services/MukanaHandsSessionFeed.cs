using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// Feeds every Mukana hands update (and the periodic re-observe that lets the 5 s null-question rule fire) into the per-show
/// <see cref="MukanaHandsSession"/>, whatever is on Preview. It resets the session when the show context changes:
/// <list type="bullet">
/// <item>a different Mukana server (the last non-null endpoint differs; a disconnect alone, endpoint null, never resets);</item>
/// <item>a different Zoom meeting (the meeting id changes, including joining or leaving one).</item>
/// </list>
/// UI-thread only, like the session.
/// </summary>
public sealed class MukanaHandsSessionFeed(MukanaHandsSession session)
{
    private Uri? _endpoint;
    private string? _meetingId;
    private bool _meetingKnown;

    public MukanaHandsSession Session { get; } = session;

    public void Observe(Uri? endpoint, string? meetingId, MukanaHands? hands, bool handsLive)
    {
        var reset = false;
        if (endpoint is not null)
        {
            if (_endpoint is not null && !Equals(_endpoint, endpoint)) reset = true;
            _endpoint = endpoint;
        }
        meetingId = string.IsNullOrWhiteSpace(meetingId) ? null : meetingId;
        if (_meetingKnown && !string.Equals(_meetingId, meetingId, StringComparison.Ordinal)) reset = true;
        _meetingId = meetingId;
        _meetingKnown = true;
        if (reset) Session.Reset();
        Session.Observe(hands, handsLive && endpoint is not null);
    }
}
