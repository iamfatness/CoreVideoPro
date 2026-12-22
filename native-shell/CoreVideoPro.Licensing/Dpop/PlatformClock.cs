namespace CoreVideoPro.Licensing;

/// <summary>
/// The platform's idea of now, for DPoP <c>iat</c> only (platform-api.md C3: the platform accepts <c>|iat − now| ≤ 300 s</c>, and
/// every DPoP 401 carries a <c>Date</c> header). Never used for lease checks: leases verify on the machine's own clock.
/// </summary>
public sealed class PlatformClock(Func<DateTimeOffset> utcNow)
{
    /// <summary>How far the platform's <c>Date</c> may sit from this clock before it is corrected.</summary>
    public const int ToleranceS = 30;

    /// <summary>The largest correction taken (100 years either way): a hostile or broken <c>Date</c> can never push <see cref="Now"/>
    /// out of range, so proofs keep being made and the next real <c>Date</c> heals the offset.</summary>
    public const long MaxOffsetS = 3_155_760_000;

    private long _offsetS;

    /// <summary>Local time plus <see cref="OffsetS"/>.</summary>
    public DateTimeOffset Now => utcNow().AddSeconds(OffsetS);

    /// <summary><see cref="Now"/> in whole Unix seconds, computed in long arithmetic (DPoP <c>iat</c>).</summary>
    public long NowUnixS => utcNow().ToUnixTimeSeconds() + OffsetS;

    /// <summary>Seconds added to local time; 0 until a server <c>Date</c> disagrees by more than <see cref="ToleranceS"/>.</summary>
    public long OffsetS => Interlocked.Read(ref _offsetS);

    /// <summary>
    /// Takes the platform's <c>Date</c>. When it differs from <see cref="Now"/> by more than <see cref="ToleranceS"/> seconds, the
    /// offset becomes the whole seconds between it and local time (so a fixed machine clock brings the offset back to 0). Returns true
    /// when the offset changed. A <c>Date</c> that agrees with the corrected clock to within the tolerance changes nothing, so
    /// whole-second jitter never flips the offset.
    /// </summary>
    public bool ObserveServerDate(DateTimeOffset serverDate)
    {
        var local = utcNow();
        var current = OffsetS;
        if (Math.Abs((serverDate - local.AddSeconds(current)).TotalSeconds) <= ToleranceS) return false;
        var next = (long)Math.Clamp(Math.Round((serverDate - local).TotalSeconds, MidpointRounding.AwayFromZero), -MaxOffsetS, MaxOffsetS);
        if (Math.Abs(next) <= ToleranceS) next = 0;
        return Interlocked.Exchange(ref _offsetS, next) != next;
    }
}
