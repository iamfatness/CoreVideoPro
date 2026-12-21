using System.Net;
using System.Net.Http.Headers;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using CoreVideoPro.Licensing;

namespace CoreVideoPro.Licensing.Tests;

/// <summary>A hand-moved clock shared by the client, the rotation and the fake platform (whose clock is this plus an offset).</summary>
internal sealed class FakeTime
{
    private long _ticks = DateTimeOffset.FromUnixTimeSeconds(1_797_724_800).UtcTicks;

    public DateTimeOffset Now
    {
        get => new(Interlocked.Read(ref _ticks), TimeSpan.Zero);
        set => Interlocked.Exchange(ref _ticks, value.UtcTicks);
    }

    public void Advance(TimeSpan by) => Interlocked.Add(ref _ticks, by.Ticks);
}

/// <summary>What the fake does with the next request to a path instead of (or as well as) its normal behaviour.</summary>
internal sealed record Scripted(ScriptKind Kind, int Status = 0, string? Body = null, DateTimeOffset? Date = null, bool NoDate = false, Action? Before = null)
{
    /// <summary>Answer with this status and body; the platform does nothing.</summary>
    public static Scripted Answer(int status, string body, DateTimeOffset? date = null, bool noDate = false) => new(ScriptKind.Answer, status, body, date, noDate);

    /// <summary>The platform acts, then the connection resets: the answer is lost.</summary>
    public static Scripted LoseAfterAct(Action? before = null) => new(ScriptKind.LoseAfterAct, Before: before);

    /// <summary>The platform acts, then the answer is held (ignoring cancellation) until <see cref="FakePlatform.ReleaseHung"/>.</summary>
    public static Scripted HangAfterAct() => new(ScriptKind.HangAfterAct);

    /// <summary>The platform acts (rotates, issues), then the client sees this status and body instead of the real answer: a Worker
    /// that committed and then failed, or an edge 5xx after the origin acted, or a 2xx the client cannot parse.</summary>
    public static Scripted ActThenAnswer(int status, string body) => new(ScriptKind.ActThenAnswer, status, body);

    /// <summary>Runs <paramref name="before"/>, then the platform behaves normally.</summary>
    public static Scripted PassThrough(Action before) => new(ScriptKind.PassThrough, Before: before);
}

internal enum ScriptKind { Answer, LoseAfterAct, HangAfterAct, PassThrough, ActThenAnswer }

/// <summary>
/// The platform's machine API (platform-api.md R1, R37-R43) in memory, for tests. Every DPoP proof is checked by the test verifier
/// below, written from C3 independently of <see cref="DpopProofs"/>; leases are signed with a test key; refresh rotation follows
/// services/platform/src/machines/refresh.ts (one retry within 120 s; anything else is reuse, which revokes the machine). It counts
/// requests, presentations and spends, and records every secret it issued or saw so tests can prove none leaks.
/// </summary>
internal sealed class FakePlatform : HttpMessageHandler
{
    public const string Origin = "https://manage.corevideo.io";
    public const string Kid = "test-key-1";
    private const long ReuseGraceS = 120;

    private readonly FakeTime _time;
    private readonly object _gate = new();
    private readonly Dictionary<string, Queue<Scripted>> _scripts = new(StringComparer.Ordinal);
    private readonly Dictionary<string, int> _requests = new(StringComparer.Ordinal);
    private readonly HashSet<string> _jtis = new(StringComparer.Ordinal);
    private readonly Dictionary<string, Machine> _machines = new(StringComparer.Ordinal);
    private readonly Dictionary<string, Credential> _credentials = new(StringComparer.Ordinal);
    private readonly Dictionary<string, AccessToken> _access = new(StringComparer.Ordinal);
    private readonly Dictionary<string, DeviceCode> _codes = new(StringComparer.Ordinal);
    private readonly List<TaskCompletionSource> _hung = [];
    private readonly List<string> _secrets = [];
    private readonly ECDsa _leaseKey = ECDsa.Create(ECCurve.NamedCurves.nistP256);

    public FakePlatform(FakeTime time) => _time = time;

    /// <summary>The platform's clock is the local clock plus this.</summary>
    public long ServerOffsetS { get; set; }

    public DateTimeOffset ServerNow => _time.Now.AddSeconds(ServerOffsetS);

    /// <summary>
    /// The platform is unreachable: every request (the health probe included) gets an edge <c>503</c> HTML page before any handler
    /// runs, so nothing is acted on. Requests are still counted.
    /// </summary>
    public bool Down { get; set; }

    /// <summary>R40 requests answered while <see cref="Down"/> (none reached the credential).</summary>
    public int RefreshRequestsWhileDown { get; private set; }

    /// <summary>R38 outcomes, one per poll: <c>pending</c>, <c>slow_down</c>, <c>approve</c>, <c>deny</c>, <c>expire</c>. Empty: pending.</summary>
    public Queue<string> DevicePolls { get; } = new();

    public HashSet<string> EnrolmentTokens { get; } = new(StringComparer.Ordinal);

    /// <summary>The tier R41 grants: <c>trial</c> (no free seat; reason <c>no-free-seats</c>) or <c>licensed</c>.</summary>
    public string LeaseTier { get; set; } = "trial";

    /// <summary>The <c>machine</c> object of the last R37 or R39 body.</summary>
    public JsonObject? LastMachineInfo { get; private set; }

    /// <summary>R40 requests whose proof verified and whose credential was known and bound to the proof's key.</summary>
    public int Presentations { get; private set; }

    /// <summary>R40 rotations (a credential spent and a new one issued).</summary>
    public int Spends { get; private set; }

    /// <summary>Set when the reuse rule fired: the machine is revoked. A correct client never trips it.</summary>
    public bool ReuseDetected { get; private set; }

    /// <summary>Any request sent <c>Authorization: Bearer</c>.</summary>
    public bool BearerSeen { get; private set; }

    /// <summary>Every refresh credential presented, in order.</summary>
    public List<string> PresentedCredentials { get; } = [];

    public Jwks Jwks
    {
        get
        {
            var q = _leaseKey.ExportParameters(false).Q;
            return new Jwks([new JwksKey(Kid, Base64Url.Encode(q.X), Base64Url.Encode(q.Y), "ES256", "sig")]);
        }
    }

    /// <summary>Every secret issued or seen: access tokens, refresh credentials, device and user codes, enrolment tokens, proofs, leases.</summary>
    public IReadOnlyList<string> Secrets
    {
        get { lock (_gate) return [.. _secrets, .. EnrolmentTokens]; }
    }

    public int Requests(string path)
    {
        lock (_gate) return _requests.GetValueOrDefault(path);
    }

    public void Script(string path, Scripted s)
    {
        lock (_gate)
        {
            if (!_scripts.TryGetValue(path, out var q)) _scripts[path] = q = new Queue<Scripted>();
            q.Enqueue(s);
        }
    }

    public void ReleaseHung()
    {
        List<TaskCompletionSource> hung;
        lock (_gate)
        {
            hung = [.. _hung];
            _hung.Clear();
        }
        foreach (var h in hung) h.TrySetResult();
    }

    /// <summary>Marks every access token issued so far as expired (the next machine call is 401 invalid_token).</summary>
    public void ExpireAccessTokens()
    {
        lock (_gate)
        {
            foreach (var t in _access.Values) t.Expired = true;
        }
    }

    public string? CurrentRefreshOf(string machineId)
    {
        lock (_gate)
        {
            return _credentials.Where(c => c.Value.MachineId == machineId && c.Value.UsedAt is null && !c.Value.Revoked).Select(c => c.Key).SingleOrDefault();
        }
    }

    public bool MachineRevoked(string machineId)
    {
        lock (_gate) return _machines[machineId].Revoked;
    }

    /// <summary>A signed-in machine for <paramref name="key"/> without the device flow (as if R38 had granted it).</summary>
    public (string MachineId, string Refresh, string Access, string Lease) SignIn(IMachineKey key, string kind = "venue")
    {
        lock (_gate)
        {
            var g = Grant(key.Thumbprint, kind);
            return (g["machine_id"]!.GetValue<string>(), g["refresh_token"]!.GetValue<string>(), g["access_token"]!.GetValue<string>(), g["lease"]!.GetValue<string>());
        }
    }

    protected override async Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken cancellationToken)
    {
        var path = request.RequestUri!.AbsolutePath;
        var body = request.Content is null ? "" : await request.Content.ReadAsStringAsync(CancellationToken.None);
        Scripted? script;
        lock (_gate)
        {
            _requests[path] = _requests.GetValueOrDefault(path) + 1;
            script = _scripts.TryGetValue(path, out var q) && q.Count > 0 ? q.Dequeue() : null;
        }
        if (Down)
        {
            lock (_gate)
            {
                if (path == "/api/machine/token") RefreshRequestsWhileDown++;
            }
            var down = Respond(503, "<html>origin unreachable</html>");
            down.Headers.Date = ServerNow;
            return down;
        }
        script?.Before?.Invoke();

        if (script is { Kind: ScriptKind.Answer })
        {
            var scripted = Respond(script.Status, script.Body);
            if (!script.NoDate) scripted.Headers.Date = script.Date ?? ServerNow;
            return scripted;
        }

        HttpResponseMessage response;
        lock (_gate)
        {
            response = Handle(request, path, body);
        }
        response.Headers.Date ??= ServerNow;

        if (script is { Kind: ScriptKind.ActThenAnswer })
        {
            response.Dispose();
            var replaced = Respond(script.Status, script.Body);
            replaced.Headers.Date = ServerNow;
            return replaced;
        }
        if (script is { Kind: ScriptKind.LoseAfterAct })
        {
            response.Dispose();
            throw new HttpRequestException("connection reset (the fake platform acted, then dropped the answer)");
        }
        if (script is { Kind: ScriptKind.HangAfterAct })
        {
            var release = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
            lock (_gate) _hung.Add(release);
            await release.Task; // ignores cancellation on purpose: a black-holed connection
        }
        return response;
    }

    private HttpResponseMessage Handle(HttpRequestMessage req, string path, string body)
    {
        var auth = req.Headers.Authorization;
        if (auth is not null && auth.Scheme.Equals("Bearer", StringComparison.OrdinalIgnoreCase)) BearerSeen = true;

        return (req.Method.Method, path) switch
        {
            ("GET", "/.well-known/jwks.json") => JwksAnswer(),
            ("GET", "/healthz") => Json(200, new JsonObject { ["ok"] = true }),
            ("POST", "/api/device/code") => DeviceCodeRoute(req, body),
            ("POST", "/api/device/token") => DeviceTokenRoute(req, body),
            ("POST", "/api/machine/enrol") => EnrolRoute(req, body),
            ("POST", "/api/machine/token") => RefreshRoute(req, body),
            ("POST", "/api/machine/lease") => MachineRoute(req, m => Json(200, LeaseBody(m))),
            ("POST", "/api/machine/sign-out") => MachineRoute(req, m => { m.Revoked = true; return Respond(204, null); }),
            ("GET", "/api/machine/me") => MachineRoute(req, m => Json(200, new JsonObject
            {
                ["machine"] = new JsonObject { ["id"] = m.Id, ["name"] = "Studio PC", ["product"] = "pro", ["kind"] = m.Kind, ["show"] = null },
                ["org"] = new JsonObject { ["id"] = "o_AAAAAAAAAAAAAAAA", ["name"] = "Studio One" },
                ["lease"] = new JsonObject { ["expires"] = ServerNow.AddDays(30).ToString("O"), ["renew_after"] = ServerNow.AddDays(1).ToString("O") },
            })),
            _ => Json(404, new JsonObject { ["error"] = "not-found" }),
        };
    }

    // ---- routes -------------------------------------------------------------------------------------------------------------

    private HttpResponseMessage JwksAnswer()
    {
        var k = Jwks.Keys[0];
        return Json(200, new JsonObject
        {
            ["keys"] = new JsonArray(new JsonObject { ["kty"] = "EC", ["crv"] = "P-256", ["kid"] = k.Kid, ["x"] = k.X, ["y"] = k.Y, ["alg"] = "ES256", ["use"] = "sig" }),
        });
    }

    private HttpResponseMessage DeviceCodeRoute(HttpRequestMessage req, string body)
    {
        var jkt = VerifyProof(req, null);
        if (jkt is null) return InvalidDpop();
        var b = JsonNode.Parse(body)!.AsObject();
        LastMachineInfo = b["machine"]!.AsObject().DeepClone().AsObject();
        var device = "cvd_" + Base64Url.Encode(RandomNumberGenerator.GetBytes(32));
        var user = "BCDF-" + RandomNumberGenerator.GetString("BCDFGHJKLMNPQRSTVWXZ", 4);
        _codes[device] = new DeviceCode(jkt);
        _secrets.Add(device);
        _secrets.Add(user);
        return Json(200, new JsonObject
        {
            ["device_code"] = device,
            ["user_code"] = user,
            ["verification_uri"] = Origin + "/activate",
            ["verification_uri_complete"] = Origin + "/activate?code=" + user,
            ["expires_in"] = 900,
            ["interval"] = 5,
        });
    }

    private HttpResponseMessage DeviceTokenRoute(HttpRequestMessage req, string body)
    {
        var jkt = VerifyProof(req, null);
        if (jkt is null) return InvalidDpop();
        var b = JsonNode.Parse(body)!.AsObject();
        if (b["grant_type"]?.GetValue<string>() != "urn:ietf:params:oauth:grant-type:device_code") return Error(400, "unsupported_grant_type");
        var device = b["device_code"]!.GetValue<string>();
        if (!_codes.TryGetValue(device, out var code)) return Error(400, "invalid_grant");
        if (code.Jkt != jkt) return InvalidDpop();
        if (code.Status != null) return Error(400, code.Status);
        var next = DevicePolls.Count > 0 ? DevicePolls.Dequeue() : "pending";
        switch (next)
        {
            case "pending": return Error(400, "authorization_pending");
            case "slow_down": return Error(400, "slow_down");
            case "deny": code.Status = "access_denied"; return Error(400, "access_denied");
            case "expire": code.Status = "expired_token"; return Error(400, "expired_token");
            default:
                code.Status = "invalid_grant"; // consumed
                return Json(200, Grant(jkt, "venue"));
        }
    }

    private HttpResponseMessage EnrolRoute(HttpRequestMessage req, string body)
    {
        var jkt = VerifyProof(req, null);
        if (jkt is null) return InvalidDpop();
        var b = JsonNode.Parse(body)!.AsObject();
        LastMachineInfo = b["machine"]!.AsObject().DeepClone().AsObject();
        if (!EnrolmentTokens.Contains(b["enrolment_token"]?.GetValue<string>() ?? "")) return Error(401, "invalid_grant");
        var hint = LastMachineInfo["kind_hint"]?.GetValue<string>();
        return Json(200, Grant(jkt, hint == "venue" ? "venue" : "cloud"));
    }

    /// <summary>R40, mirroring services/platform/src/machines/refresh.ts rotate().</summary>
    private HttpResponseMessage RefreshRoute(HttpRequestMessage req, string body)
    {
        var jkt = VerifyProof(req, null);
        if (jkt is null) return InvalidDpop();
        var b = JsonNode.Parse(body)!.AsObject();
        if (b["grant_type"]?.GetValue<string>() != "refresh_token") return Error(400, "unsupported_grant_type");
        var token = b["refresh_token"]?.GetValue<string>() ?? "";
        if (!_credentials.TryGetValue(token, out var c)) return Error(400, "invalid_grant");
        var m = _machines[c.MachineId];
        if (m.Jkt != jkt) return InvalidDpop(); // nothing spent

        Presentations++;
        PresentedCredentials.Add(token);
        var now = ServerNow.ToUnixTimeSeconds();
        HttpResponseMessage Reuse()
        {
            ReuseDetected = true;
            m.Revoked = true;
            foreach (var other in _credentials.Values.Where(x => x.Family == c.Family)) other.Revoked = true;
            return Error(400, "invalid_grant");
        }
        if (c.Revoked) return c.Superseded ? Reuse() : Error(400, "invalid_grant");
        var retry = c.UsedAt is not null;
        if (retry)
        {
            var s = _credentials[c.Successor!];
            var graceful = c.Retries == 0 && s.UsedAt is null && !s.Revoked && now - c.UsedAt!.Value <= ReuseGraceS;
            if (!graceful) return Reuse();
        }
        if (m.Revoked) return Error(403, "machine-revoked");

        var next = NewCredential(m.Id, c.Family);
        if (retry)
        {
            var old = _credentials[c.Successor!];
            old.Revoked = true;
            old.Superseded = true;
            c.Retries++;
        }
        else
        {
            c.UsedAt = now;
        }
        c.Successor = next;
        Spends++;
        return Json(200, new JsonObject
        {
            ["access_token"] = NewAccess(m),
            ["token_type"] = "DPoP",
            ["expires_in"] = 3600,
            ["refresh_token"] = next,
        });
    }

    private HttpResponseMessage MachineRoute(HttpRequestMessage req, Func<Machine, HttpResponseMessage> then)
    {
        var auth = req.Headers.Authorization;
        if (auth is null || !auth.Scheme.Equals("DPoP", StringComparison.OrdinalIgnoreCase) || auth.Parameter is null ||
            !_access.TryGetValue(auth.Parameter, out var at) || at.Expired || at.Exp <= ServerNow.ToUnixTimeSeconds())
        {
            var r = Error(401, "invalid_token");
            r.Headers.WwwAuthenticate.ParseAdd("DPoP algs=\"ES256\", error=\"invalid_token\"");
            return r;
        }
        var jkt = VerifyProof(req, auth.Parameter);
        var m = _machines[at.MachineId];
        if (jkt is null || jkt != m.Jkt) return InvalidDpop();
        if (m.Revoked) return Error(403, "machine-revoked");
        return then(m);
    }

    // ---- issuing -------------------------------------------------------------------------------------------------------------

    private JsonObject Grant(string jkt, string kind)
    {
        var m = new Machine("m_" + Base64Url.Encode(RandomNumberGenerator.GetBytes(12)), jkt, kind);
        _machines[m.Id] = m;
        var refresh = NewCredential(m.Id, family: null);
        return new JsonObject
        {
            ["machine_id"] = m.Id,
            ["org"] = new JsonObject { ["id"] = "o_AAAAAAAAAAAAAAAA", ["name"] = "Studio One" },
            ["show"] = new JsonObject { ["id"] = "s_AAAAAAAAAAAAAAAA", ["name"] = "Office Hours", ["slug"] = "office-hours" },
            ["kind"] = kind,
            ["access_token"] = NewAccess(m),
            ["token_type"] = "DPoP",
            ["expires_in"] = 3600,
            ["refresh_token"] = refresh,
            ["lease"] = SignLease(m, "licensed"),
        };
    }

    private JsonObject LeaseBody(Machine m)
    {
        var issued = ServerNow.ToUnixTimeSeconds();
        var (renew, ttl) = m.Kind == "venue" ? (86_400L, 2_592_000L) : (3_600L, 21_600L);
        return new JsonObject
        {
            ["lease"] = SignLease(m, LeaseTier),
            ["renew_after"] = DateTimeOffset.FromUnixTimeSeconds(issued + renew).ToString("yyyy-MM-ddTHH:mm:ss.fffZ"),
            ["expires"] = DateTimeOffset.FromUnixTimeSeconds(issued + ttl).ToString("yyyy-MM-ddTHH:mm:ss.fffZ"),
            ["tier"] = LeaseTier,
            ["reason"] = LeaseTier == "trial" ? "no-free-seats" : null,
        };
    }

    private string SignLease(Machine m, string tier)
    {
        var issued = ServerNow.ToUnixTimeSeconds();
        var (renew, ttl) = m.Kind == "venue" ? (86_400L, 2_592_000L) : (3_600L, 21_600L);
        var header = $$"""{"alg":"ES256","typ":"cvp-lease+jwt","kid":"{{Kid}}"}""";
        var claims = new JsonObject
        {
            ["iss"] = Origin,
            ["lid"] = "l_" + Base64Url.Encode(RandomNumberGenerator.GetBytes(12)),
            ["org"] = "o_AAAAAAAAAAAAAAAA",
            ["machine"] = m.Id,
            ["product"] = "pro",
            ["jkt"] = m.Jkt,
            ["issued"] = issued,
            ["renew_after"] = issued + renew,
            ["expires"] = issued + ttl,
            ["kind"] = m.Kind,
            ["tier"] = tier,
        }.ToJsonString();
        var input = Base64Url.Encode(Encoding.UTF8.GetBytes(header)) + "." + Base64Url.Encode(Encoding.UTF8.GetBytes(claims));
        var sig = _leaseKey.SignData(Encoding.ASCII.GetBytes(input), HashAlgorithmName.SHA256, DSASignatureFormat.IeeeP1363FixedFieldConcatenation);
        var lease = input + "." + Base64Url.Encode(sig);
        _secrets.Add(lease);
        return lease;
    }

    private string NewCredential(string machineId, string? family)
    {
        var token = "cvr_" + Base64Url.Encode(RandomNumberGenerator.GetBytes(32));
        _credentials[token] = new Credential(machineId, family ?? token);
        _secrets.Add(token);
        return token;
    }

    private string NewAccess(Machine m)
    {
        var token = "at." + Base64Url.Encode(RandomNumberGenerator.GetBytes(24)) + ".sig";
        _access[token] = new AccessToken(m.Id, ServerNow.ToUnixTimeSeconds() + 3600);
        _secrets.Add(token);
        return token;
    }

    // ---- the test DPoP verifier (C3) ----------------------------------------------------------------------------------------

    /// <summary>The proof key's thumbprint when the request's DPoP proof verifies (C3), else null.</summary>
    private string? VerifyProof(HttpRequestMessage req, string? accessToken)
    {
        if (!req.Headers.TryGetValues("DPoP", out var values)) return null;
        var list = values.ToList();
        if (list.Count != 1) return null;
        var proof = list[0];
        _secrets.Add(proof);
        var parts = proof.Split('.');
        if (parts.Length != 3) return null;
        var headerBytes = Base64Url.Decode(parts[0]);
        var claimBytes = Base64Url.Decode(parts[1]);
        var sig = Base64Url.Decode(parts[2]);
        if (headerBytes is null || claimBytes is null || sig is not { Length: 64 }) return null;
        using var header = JsonDocument.Parse(headerBytes);
        using var claims = JsonDocument.Parse(claimBytes);
        var h = header.RootElement;
        var c = claims.RootElement;
        if (!SameNames(h, "typ", "alg", "jwk") || h.GetProperty("typ").GetString() != "dpop+jwt" || h.GetProperty("alg").GetString() != "ES256") return null;
        var jwk = h.GetProperty("jwk");
        if (!SameNames(jwk, "kty", "crv", "x", "y") || jwk.GetProperty("kty").GetString() != "EC" || jwk.GetProperty("crv").GetString() != "P-256") return null;
        var x = jwk.GetProperty("x").GetString()!;
        var y = jwk.GetProperty("y").GetString()!;

        using (var ec = ECDsa.Create(new ECParameters { Curve = ECCurve.NamedCurves.nistP256, Q = new ECPoint { X = Base64Url.Decode(x), Y = Base64Url.Decode(y) } }))
        {
            var input = Encoding.ASCII.GetBytes(parts[0] + "." + parts[1]);
            if (!ec.VerifyData(input, sig, HashAlgorithmName.SHA256, DSASignatureFormat.IeeeP1363FixedFieldConcatenation)) return null;
        }

        if (!c.TryGetProperty("jti", out var jti) || jti.GetString() is not { Length: >= 16 and <= 128 } jtiText) return null;
        if (!c.TryGetProperty("htm", out var htm) || htm.GetString() != req.Method.Method) return null;
        if (!c.TryGetProperty("htu", out var htu) || htu.GetString() != Origin + req.RequestUri!.AbsolutePath) return null;
        if (!c.TryGetProperty("iat", out var iat) || iat.ValueKind != JsonValueKind.Number || !iat.TryGetInt64(out var iatS)) return null;
        if (Math.Abs(iatS - ServerNow.ToUnixTimeSeconds()) > 300) return null;
        if (accessToken is not null)
        {
            var ath = Base64Url.Encode(SHA256.HashData(Encoding.UTF8.GetBytes(accessToken)));
            if (!c.TryGetProperty("ath", out var a) || a.GetString() != ath) return null;
        }
        var jkt = JwkThumbprint.Of(new PublicJwk(x, y));
        if (!_jtis.Add(jkt + "." + jtiText)) return null; // a replayed proof
        return jkt;
    }

    private static bool SameNames(JsonElement e, params string[] names) =>
        e.ValueKind == JsonValueKind.Object && e.EnumerateObject().Select(p => p.Name).Order(StringComparer.Ordinal).SequenceEqual(names.Order(StringComparer.Ordinal));

    // ---- responses -----------------------------------------------------------------------------------------------------------

    private HttpResponseMessage InvalidDpop()
    {
        var r = Error(401, "invalid_dpop_proof");
        r.Headers.Date = ServerNow;
        r.Headers.WwwAuthenticate.ParseAdd("DPoP algs=\"ES256\", error=\"invalid_dpop_proof\"");
        return r;
    }

    private static HttpResponseMessage Error(int status, string code) => Json(status, new JsonObject { ["error"] = code });

    private static HttpResponseMessage Json(int status, JsonObject body) => Respond(status, body.ToJsonString());

    private static HttpResponseMessage Respond(int status, string? body)
    {
        var r = new HttpResponseMessage((HttpStatusCode)status);
        if (body is not null) r.Content = new StringContent(body, Encoding.UTF8, new MediaTypeHeaderValue("application/json"));
        return r;
    }

    protected override void Dispose(bool disposing)
    {
        if (disposing)
        {
            ReleaseHung();
            _leaseKey.Dispose();
        }
        base.Dispose(disposing);
    }

    private sealed record Machine(string Id, string Jkt, string Kind)
    {
        public bool Revoked { get; set; }
    }

    private sealed class Credential(string machineId, string family)
    {
        public string MachineId { get; } = machineId;
        public string Family { get; } = family;
        public long? UsedAt { get; set; }
        public string? Successor { get; set; }
        public int Retries { get; set; }
        public bool Revoked { get; set; }
        public bool Superseded { get; set; }
    }

    private sealed class AccessToken(string machineId, long exp)
    {
        public string MachineId { get; } = machineId;
        public long Exp { get; } = exp;
        public bool Expired { get; set; }
    }

    private sealed class DeviceCode(string jkt)
    {
        public string Jkt { get; } = jkt;
        public string? Status { get; set; }
    }
}
