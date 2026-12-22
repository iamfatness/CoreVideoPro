using System.Globalization;
using System.Text;
using System.Text.Json;

namespace CoreVideoPro.Licensing;

/// <summary>
/// The <c>machine</c> object of R37 and R39: <c>{name (1-80), os (1-40), kind_hint:"venue"|"cloud"|null}</c>.
/// </summary>
public sealed record MachineInfo(string Name, string Os, string? KindHint)
{
    public const int MaxName = 80;
    public const int MaxOs = 40;

    /// <summary>This PC: <see cref="Environment.MachineName"/> and <c>"Windows " + build</c>.</summary>
    public static MachineInfo ForThisMachine(string? kindHint) =>
        new MachineInfo(Environment.MachineName, "Windows " + Environment.OSVersion.Version.Build.ToString(CultureInfo.InvariantCulture), kindHint).Clamped();

    /// <summary>
    /// Trimmed and cut to the platform's limits (on a text-element boundary, so no surrogate pair is split), control characters
    /// replaced by spaces (the platform refuses them). Throws <see cref="ArgumentException"/> for an empty field or a kind hint other
    /// than <c>venue</c>, <c>cloud</c> or null.
    /// </summary>
    public MachineInfo Clamped()
    {
        if (KindHint is not (null or "venue" or "cloud")) throw new ArgumentException("kind hint must be venue, cloud or null", nameof(KindHint));
        return new MachineInfo(Clean(Name, MaxName, nameof(Name)), Clean(Os, MaxOs, nameof(Os)), KindHint);
    }

    private static string Clean(string value, int max, string field)
    {
        var text = new string((value ?? "").Select(c => char.IsControl(c) ? ' ' : c).ToArray()).Trim();
        if (text.Length > max)
        {
            var cut = new StringBuilder();
            var e = StringInfo.GetTextElementEnumerator(text);
            while (e.MoveNext() && cut.Length + e.GetTextElement().Length <= max) cut.Append(e.GetTextElement());
            text = cut.ToString().Trim();
        }
        if (text.Length == 0) throw new ArgumentException($"machine {field} is empty", field);
        return text;
    }
}

/// <summary>R37. <see cref="DeviceCode"/> is a secret; <see cref="UserCode"/> is shown on screen only. Neither prints.</summary>
public sealed record DeviceCodeAnswer(string DeviceCode, string UserCode, Uri VerificationUri, Uri VerificationUriComplete, int ExpiresIn, int Interval)
{
    private bool PrintMembers(StringBuilder b)
    {
        b.Append($"DeviceCode = <redacted>, UserCode = <redacted>, VerificationUri = {VerificationUri}, VerificationUriComplete = <redacted>, ");
        b.Append($"ExpiresIn = {ExpiresIn}, Interval = {Interval}");
        return true;
    }
}

public sealed record OrgRef(string Id, string Name);

public sealed record ShowRef(string Id, string Name, string Slug);

/// <summary>The MachineGrant of R38 and R39. The access token, refresh credential and lease never print.</summary>
public sealed record MachineGrant(string MachineId, OrgRef Org, ShowRef? Show, string Kind, string AccessToken, int ExpiresIn, string RefreshToken, string Lease)
{
    private bool PrintMembers(StringBuilder b)
    {
        b.Append($"MachineId = {MachineId}, Org = {Org}, Show = {Show?.ToString() ?? "null"}, Kind = {Kind}, AccessToken = <redacted>, ");
        b.Append($"ExpiresIn = {ExpiresIn}, RefreshToken = <redacted>, Lease = <redacted>");
        return true;
    }
}

/// <summary>R40: <c>{access_token, token_type:"DPoP", expires_in, refresh_token}</c>. Neither secret prints.</summary>
public sealed record RefreshAnswer(string AccessToken, int ExpiresIn, string RefreshToken)
{
    private bool PrintMembers(StringBuilder b)
    {
        b.Append($"AccessToken = <redacted>, ExpiresIn = {ExpiresIn}, RefreshToken = <redacted>");
        return true;
    }
}

/// <summary>R41. The lease JWS never prints.</summary>
public sealed record LeaseAnswer(string Lease, DateTimeOffset RenewAfter, DateTimeOffset Expires, string Tier, string? Reason)
{
    private bool PrintMembers(StringBuilder b)
    {
        b.Append($"Lease = <redacted>, RenewAfter = {RenewAfter:O}, Expires = {Expires:O}, Tier = {Tier}, Reason = {Reason ?? "null"}");
        return true;
    }
}

/// <summary>R43: <c>{machine:{id,name,product,kind,show|null}, org:{id,name}, lease:{expires,renew_after}|null}</c>. No secrets.</summary>
public sealed record MachineMe(MachineMe.MachineRef Machine, OrgRef Org, MachineMe.LiveLease? Lease)
{
    public sealed record MachineRef(string Id, string Name, string Product, string Kind, ShowRef? Show);

    /// <summary>The live licensed lease; null for a trial machine.</summary>
    public sealed record LiveLease(DateTimeOffset Expires, DateTimeOffset RenewAfter);
}

/// <summary>One R38 poll's outcome. <see cref="Granted"/> prints redacted (its grant does).</summary>
public abstract record DevicePoll
{
    private DevicePoll() { }

    /// <summary><c>authorization_pending</c>: poll again after the interval.</summary>
    public sealed record Pending : DevicePoll;

    /// <summary><c>slow_down</c>: add 5 s to the interval (RFC 8628 3.5), then poll again.</summary>
    public sealed record SlowDown : DevicePoll;

    public sealed record Granted(MachineGrant Grant) : DevicePoll;

    /// <summary><c>access_denied</c> (terminal).</summary>
    public sealed record Denied : DevicePoll;

    /// <summary><c>expired_token</c>, or the code's lifetime ran out (terminal).</summary>
    public sealed record Expired : DevicePoll;

    /// <summary>Anything else (terminal unless <see cref="PlatformException.Transport"/> or a 429/5xx, which the poll loop rides out).</summary>
    public sealed record Failed(PlatformException Error) : DevicePoll;
}

/// <summary>Strict readers for platform answers: a missing or mistyped field is <see cref="PlatformException.Unexpected"/>.</summary>
internal static class Strict
{
    public const int MaxText = 8192;

    public static string Text(JsonElement o, string name, int status, int max = MaxText)
    {
        if (o.ValueKind != JsonValueKind.Object || !o.TryGetProperty(name, out var v) || v.ValueKind != JsonValueKind.String) throw PlatformException.Unexpected(status);
        var s = v.GetString();
        if (string.IsNullOrEmpty(s) || s.Length > max) throw PlatformException.Unexpected(status);
        return s;
    }

    public static string? OptionalText(JsonElement o, string name, int status)
    {
        if (o.ValueKind != JsonValueKind.Object) throw PlatformException.Unexpected(status);
        if (!o.TryGetProperty(name, out var v) || v.ValueKind == JsonValueKind.Null) return null;
        return Text(o, name, status);
    }

    public static int PositiveInt(JsonElement o, string name, int status, int max)
    {
        if (o.ValueKind != JsonValueKind.Object || !o.TryGetProperty(name, out var v) || v.ValueKind != JsonValueKind.Number ||
            !v.TryGetInt32(out var n) || n <= 0 || n > max)
        {
            throw PlatformException.Unexpected(status);
        }
        return n;
    }

    public static JsonElement Object(JsonElement o, string name, int status)
    {
        if (o.ValueKind != JsonValueKind.Object || !o.TryGetProperty(name, out var v) || v.ValueKind != JsonValueKind.Object) throw PlatformException.Unexpected(status);
        return v;
    }

    public static JsonElement? OptionalObject(JsonElement o, string name, int status)
    {
        if (o.ValueKind != JsonValueKind.Object) throw PlatformException.Unexpected(status);
        if (!o.TryGetProperty(name, out var v) || v.ValueKind == JsonValueKind.Null) return null;
        if (v.ValueKind != JsonValueKind.Object) throw PlatformException.Unexpected(status);
        return v;
    }

    public static DateTimeOffset Time(JsonElement o, string name, int status)
    {
        var s = Text(o, name, status, 64);
        if (!DateTimeOffset.TryParse(s, CultureInfo.InvariantCulture, DateTimeStyles.AssumeUniversal | DateTimeStyles.AdjustToUniversal, out var t) ||
            !s.Contains('T', StringComparison.Ordinal))
        {
            throw PlatformException.Unexpected(status);
        }
        return t;
    }

    public static string OneOf(JsonElement o, string name, int status, params string[] allowed)
    {
        var s = Text(o, name, status, 64);
        if (!allowed.Contains(s, StringComparer.Ordinal)) throw PlatformException.Unexpected(status);
        return s;
    }

    public static OrgRef Org(JsonElement o, int status)
    {
        var org = Object(o, "org", status);
        return new OrgRef(Text(org, "id", status, 64), Text(org, "name", status, 200));
    }

    public static ShowRef? Show(JsonElement o, int status) =>
        OptionalObject(o, "show", status) is { } s ? new ShowRef(Text(s, "id", status, 64), Text(s, "name", status, 200), Text(s, "slug", status, 200)) : null;
}
