namespace CoreVideoPro.Licensing;

/// <summary>Why a platform token was refused (services/platform/src/verify/jws.ts TokenErrorReason).</summary>
public enum TokenErrorReason
{
    Malformed,
    BadAlg,
    WrongType,
    UnknownKid,
    BadSignature,
    Expired,
    IatInFuture,
    BadIss,
    BadClaims,
    WrongMachine,
}

public static class TokenErrorReasonExtensions
{
    /// <summary>The platform's wire name, e.g. <c>bad-claims</c>.</summary>
    public static string Wire(this TokenErrorReason reason) => reason switch
    {
        TokenErrorReason.Malformed => "malformed",
        TokenErrorReason.BadAlg => "bad-alg",
        TokenErrorReason.WrongType => "wrong-type",
        TokenErrorReason.UnknownKid => "unknown-kid",
        TokenErrorReason.BadSignature => "bad-signature",
        TokenErrorReason.Expired => "expired",
        TokenErrorReason.IatInFuture => "iat-in-future",
        TokenErrorReason.BadIss => "bad-iss",
        TokenErrorReason.BadClaims => "bad-claims",
        TokenErrorReason.WrongMachine => "wrong-machine",
        _ => throw new ArgumentOutOfRangeException(nameof(reason)),
    };
}

/// <summary>A refused platform token. The message is the reason only; it never quotes the token.</summary>
public sealed class TokenException(TokenErrorReason reason) : Exception(reason.Wire())
{
    public TokenErrorReason Reason { get; } = reason;
}
