using System.Text;
using System.Text.Json;
using CoreVideoPro.MediaCore.Contracts;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>One graphics command boundary for operator and HTTP/OSC intents.
/// An accepted result is native admission, never inferred preparation/delivery.</summary>
public sealed class GraphicsCommandGateway
{
    private readonly Func<bool> _running;
    private readonly Func<NativeMediaCoreStateSnapshot?> _observe;
    private readonly Func<IReadOnlyList<NativeMediaCoreCommand>, CancellationToken, Task<NativeMediaCoreStateSnapshot>> _send;
    private readonly IGraphicsPackageReader? _packages;
    private readonly Func<IReadOnlyList<string>, CancellationToken, Task<NativeGraphicsThumbnailFetchResult>>? _fetch;
    private int _sending, _sendingThumbnail;
    /// <summary>graphics.authority.set keeps its id but only selects "instances" (P1 Task 10, #1166).</summary>
    public const string ThumbnailAction = "graphics.template.thumbnail";
    /// <summary>A thumbnail was not sent because an operator command (or another thumbnail) was in flight. Transient: the caller retries a bounded number of times.</summary>
    public const string ThumbnailYielded = "thumbnail-yielded";
    public const string LegacyAuthorityRetired = "The legacy lower third was retired in 1.3.";

    public GraphicsCommandGateway(IMediaCoreBridge bridge)
        : this(() => bridge.Running && bridge.Profile?.HasAvailableCapability("graphics-instances") == true, () => bridge.LastSnapshot,
            (commands, cancellation) => bridge.SyncAsync(commands, cancellationToken: cancellation),
            new GraphicsPackageReader(Environment.GetEnvironmentVariable("COREVIDEO_GRAPHICS_ASSET_ROOT") ?? CoreVideoAppData.PathOf("graphics")),
            (keys, cancellation) => bridge.FetchGraphicsThumbnailsAsync(keys, cancellation)) { }

    /// <param name="fetch">Row thumbnail pixels (<c>graphics-template-thumbnail-fetch</c>, P2 Task 12); null when the transport has none.</param>
    public GraphicsCommandGateway(Func<bool> running, Func<NativeMediaCoreStateSnapshot?> observe,
        Func<IReadOnlyList<NativeMediaCoreCommand>, CancellationToken, Task<NativeMediaCoreStateSnapshot>> send, IGraphicsPackageReader? packages = null,
        Func<IReadOnlyList<string>, CancellationToken, Task<NativeGraphicsThumbnailFetchResult>>? fetch = null)
        => (_running, _observe, _send, _packages, _fetch) = (running, observe, send, packages, fetch);

    public Task<NativeGraphicsOperationResult> InvokeAsync(string action, string request,
        CancellationToken cancellationToken = default) => InvokeCoreAsync(action, request, false, cancellationToken);

    public GraphicsSocialPlayout CreateSocialPlayout(bool slotsEnabled = false) => new(
        (action, request, cancellation) => InvokeCoreAsync(action, request, true, cancellation),
        () => _observe()?.Graphics) { SlotsEnabled = slotsEnabled };

    private async Task<NativeGraphicsOperationResult> InvokeCoreAsync(string action, string request,
        bool socialReview, CancellationToken cancellationToken)
    {
        cancellationToken.ThrowIfCancellationRequested();
        if (action == "graphics.authority.set" && GraphicsCommandRequest.RequestsLegacyAuthority(request))
            return Refuse("", LegacyAuthorityRetired);
        var observed = _observe()?.Graphics;
        if (!_running() || observed is not { SchemaVersion: 1 } || string.IsNullOrEmpty(observed.CoreEpoch))
            return Refuse("", "graphics-native-state-unavailable");
        if (!GraphicsCommandRequest.TryBuild(action, request, observed, out var command, out var requestId, out var error))
            return Refuse(requestId, error);
        var clientId = command!.ExtensionData!["graphics"].GetProperty("clientId").GetString();
        if ((clientId == GraphicsSocialPlayout.ClientId) != socialReview)
            return Refuse(requestId, "social-graphics-require-operator-review");
        // File expansion is independent of the short command admission gate:
        // importing a package cannot block an operator's Hide or Clear.
            if (action == "graphics.template.install" && command!.ExtensionData!["graphics"].TryGetProperty("packagePath", out var packagePath))
            {
                if (_packages is null) return Refuse(requestId, "graphics-package-import-unavailable");
                GraphicsPackageInput input;
                try { input = await _packages.ReadAsync(packagePath.GetString()!, cancellationToken).ConfigureAwait(false); }
                catch (Exception ex) when (ex is IOException or InvalidDataException or UnauthorizedAccessException or JsonException or ArgumentException or InvalidOperationException)
                { return Refuse(requestId, "graphics-package-invalid: " + ex.Message); }
                var body = command.ExtensionData["graphics"].EnumerateObject().ToDictionary(p => p.Name, p => p.Value.Clone(), StringComparer.Ordinal);
                body.Remove("packagePath"); body["manifest"] = JsonSerializer.SerializeToElement(input.Manifest);
                body["packageRoot"] = JsonSerializer.SerializeToElement(input.PackageRoot);
                if (!GraphicsCommandRequest.TryBuild(action, JsonSerializer.Serialize(body), observed, out command, out requestId, out error)) return Refuse(requestId, error);
            }
        // Row thumbnails (cosmetic) have their own lane and YIELD: an operator command never sees the thumbnail flag, so it is never
        // refused because of one, and a thumbnail is not sent while an operator command is in flight.
        var thumbnail = action == ThumbnailAction;
        if (thumbnail)
        {
            if (Volatile.Read(ref _sending) != 0) return Refuse(requestId, ThumbnailYielded);
            if (Interlocked.CompareExchange(ref _sendingThumbnail, 1, 0) != 0) return Refuse(requestId, ThumbnailYielded);
        }
        else if (Interlocked.CompareExchange(ref _sending, 1, 0) != 0) return Refuse(requestId, "graphics-command-overloaded");
        try
        {
            var response = await _send([command!], cancellationToken).ConfigureAwait(false);
            var result = response.Graphics?.Operations.LastOrDefault(r=>r.RequestId==requestId && r.ClientId==clientId) ?? response.Graphics?.LastResult;
            if (response.Graphics?.CoreEpoch != observed.CoreEpoch || result?.RequestId != requestId || (result.ClientId.Length>0 && result.ClientId!=clientId))
                return Refuse(requestId, "graphics-result-not-correlated");
            // Programme final review I3: the core's capacity code is never an operator-facing reply (UI, Companion, OSC, the control API).
            return !result.Accepted && GraphicsOperateWords.IsCapacityCode(result.Reason) ? result with { Reason = GraphicsOperateWords.ForOperator(result.Reason) } : result;
        }
        catch (MediaCoreCommandOverloadedException) { return Refuse(requestId, "graphics-command-overloaded"); }
        finally { Volatile.Write(ref thumbnail ? ref _sendingThumbnail : ref _sending, 0); }
    }

    /// <summary>Fetches the PNGs of up to 16 ready row-thumbnail keys (P2 Task 12). Cosmetic: it shares the row-thumbnail lane, so it is
    /// not sent while an operator command (or another thumbnail send) is in flight (<see cref="ThumbnailYielded"/>), and an operator
    /// command never sees it. The core answers it without coreMutex. Never throws for a refusal.</summary>
    public async Task<NativeGraphicsThumbnailFetchResult> FetchThumbnailsAsync(IReadOnlyList<string> keys, CancellationToken cancellationToken = default)
    {
        cancellationToken.ThrowIfCancellationRequested();
        if (keys.Count is 0 or > GraphicsRowThumbnails.FetchKeyLimit|| keys.Any(k => string.IsNullOrEmpty(k) || k.Length > 128))
            return NativeGraphicsThumbnailFetchResult.Refuse("invalid-thumbnail-fetch");
        if (_fetch is null) return NativeGraphicsThumbnailFetchResult.Refuse("thumbnail-fetch-unavailable");
        if (!_running()) return NativeGraphicsThumbnailFetchResult.Refuse("graphics-native-state-unavailable");
        if (Volatile.Read(ref _sending) != 0) return NativeGraphicsThumbnailFetchResult.Refuse(ThumbnailYielded);
        if (Interlocked.CompareExchange(ref _sendingThumbnail, 1, 0) != 0) return NativeGraphicsThumbnailFetchResult.Refuse(ThumbnailYielded);
        try { return await _fetch(keys, cancellationToken).ConfigureAwait(false); }
        catch (MediaCoreCommandOverloadedException) { return NativeGraphicsThumbnailFetchResult.Refuse("graphics-command-overloaded"); }
        catch (Exception ex) when (ex is InvalidOperationException or TimeoutException or IOException or JsonException)
        { return NativeGraphicsThumbnailFetchResult.Refuse("thumbnail-fetch-failed: " + ex.Message); }
        finally { Volatile.Write(ref _sendingThumbnail, 0); }
    }

    private static NativeGraphicsOperationResult Refuse(string requestId, string reason) =>
        new() { RequestId = requestId, Accepted = false, Reason = reason };
}

/// <summary>Bounded scalar-registry JSON request parser. Native validation remains
/// authoritative; this is not an arbitrary property setter or a second renderer.</summary>
public static class GraphicsCommandRequest
{
    private static readonly IReadOnlyDictionary<string, string[]> Parameters = new Dictionary<string, string[]>(StringComparer.Ordinal)
    {
        ["graphics.automation.configure"] = ["configuration","expectedAutomationRevision"], ["graphics.automation.control"] = ["action","mode","expectedAutomationRevision","expectedActivationRevision"],
        ["graphics.authority.set"] = ["family", "authority"],
        ["graphics.instance.create"] = ["templateId", "templateVersion", "scope", "sceneId", "sceneIds", "exceptSceneIds", "followScene", "tieOrder", "sourceId", "fields", "style", "palette", "motionStyle", "animations", "binding", "placement", "image", "slot", "stack", "slotGroup", "tile"],
        ["graphics.instance.update"] = ["label","rackOrder","templateVersion", "target", "sourceId", "fields", "style", "palette", "motionStyle", "animations", "binding", "placement", "image", "slot", "stack", "slotGroup", "scope", "sceneId", "sceneIds", "exceptSceneIds", "followScene", "tieOrder", "tile", "whileUndrawn"],
        ["graphics.instance.cue"] = ["rideTake", "cueOwner"], ["graphics.instance.trigger"] = ["action", "target", "cueOwner"],
        ["graphics.clock.control"] = ["action","configuration","expectedClockRevision"],
        ["graphics.slots.configure"] = ["replaceTiming", "lowerThirdSuspendsTileNames"],
        // P3: arms (or clears) "no tie entries" for the next cut into a scene. No instance; an operator-lane command.
        ["graphics.cut.ties"] = ["sceneId", "suppressEntries"],
        // P4: one atomic Show or Hide of every instance in a slot group (Tile names). No instance, an operator-lane command.
        ["graphics.group.trigger"] = ["slotGroup", "action", "excludeIds"],
        ["graphics.instance.remove"] = [], ["graphics.program.clear"] = ["channel"],
        ["graphics.template.install"] = ["manifest", "packageRoot", "packagePath"], ["graphics.template.list"] = ["includeThumbnails", "palette"],
        ["graphics.template.remove"] = ["templateId", "templateVersion"],
        // P2 Task 10: a row's template and fields rendered off Program. No instance, no revision.
        ["graphics.template.thumbnail"] = ["subjectId", "templateId", "templateVersion", "fields", "style", "palette", "motionStyle", "image", "retainSubjects"]
    };
    private static readonly HashSet<string> Common = new(StringComparer.Ordinal)
        { "schemaVersion", "requestId", "clientId", "coreEpoch", "instanceId", "expectedRevision" };
    private static readonly HashSet<string> StyleStrings = new(StringComparer.Ordinal)
        { "preset", "anchor", "fontFamily", "nameColor", "titleColor", "backgroundColor", "accentColor" };
    private static readonly HashSet<string> StyleNumbers = new(StringComparer.Ordinal)
        { "nameSize", "titleSize", "backgroundOpacity", "padding", "width", "cornerRadius", "safeOffsetX", "safeOffsetY", "logoScale" };
    private static readonly JsonSerializerOptions JsonOptions = new(JsonSerializerDefaults.Web);

    /// <summary>The graphics actions the control API (HTTP, OSC, Companion) exposes. Row thumbnails are the shell's own request to the core
    /// for the pictures on its rows; they are not an operator or remote action, so they are not listed here.</summary>
    public static IReadOnlyCollection<string> Actions => Parameters.Keys.Where(action => action != "graphics.template.thumbnail").ToArray();

    /// <summary>True when a graphics.authority.set body asks for the retired "legacy" authority. Malformed JSON is
    /// not this refusal; the ordinary admission reports it.</summary>
    public static bool RequestsLegacyAuthority(string request)
    {
        try {
            using var document = JsonDocument.Parse(request, new JsonDocumentOptions { MaxDepth = 4 });
            return document.RootElement.ValueKind == JsonValueKind.Object && document.RootElement.TryGetProperty("authority", out var authority) &&
                authority.ValueKind == JsonValueKind.String && authority.GetString() == "legacy";
        } catch (JsonException) { return false; }
    }

    public static bool TryBuild(string action, string request, NativeGraphicsState observed,
        out NativeMediaCoreCommand? command, out string requestId, out string error)
    {
        command = null; requestId = ""; error = "invalid-graphics-request";
        if (!Parameters.TryGetValue(action, out var specific)) { error = "unsupported-graphics-action"; return false; }
        var limit = action == "graphics.template.install" ? 2 * 1024 * 1024 : action=="graphics.automation.configure"?65536:32768;
        if (request.Length > limit || Encoding.UTF8.GetByteCount(request) > limit) return false;
        try
        {
            using var document = JsonDocument.Parse(request, new JsonDocumentOptions { MaxDepth = action=="graphics.automation.configure"?8:4 });
            var body = document.RootElement;
            if (!GraphicsOperationIdentityContract.Validate(body) || Number(body, "schemaVersion") != 1) return false;
            requestId = body.GetProperty("requestId").GetString()!;
            if (!Id(requestId) || !Id(body.GetProperty("clientId").GetString()!)) return false;
            if (body.GetProperty("coreEpoch").GetString() != observed.CoreEpoch) { error = "core-epoch-conflict"; return false; }
            var names = new HashSet<string>(StringComparer.Ordinal);
            foreach (var property in body.EnumerateObject())
            {
                if (!names.Add(property.Name) || (!Common.Contains(property.Name) && !specific.Contains(property.Name, StringComparer.Ordinal)))
                { error = "unsupported-or-duplicate-request-field"; return false; }
                if(property.Name=="slot" && (property.Value.ValueKind!=JsonValueKind.String || !GraphicsSlots.All.Contains(property.Value.GetString()!,StringComparer.Ordinal))) { error="invalid-slot"; return false; }
                if(property.Name=="replaceTiming" && (property.Value.ValueKind!=JsonValueKind.String || !GraphicsSlots.ReplaceTimings.Contains(property.Value.GetString()!,StringComparer.Ordinal))) { error="invalid-slot-settings"; return false; }
                if(property.Name is "stack" or "lowerThirdSuspendsTileNames" && property.Value.ValueKind is not (JsonValueKind.True or JsonValueKind.False)) { error=property.Name=="stack"?"invalid-slot":"invalid-slot-settings"; return false; }
                if (property.Name is "sceneIds" or "exceptSceneIds") { if (!ValidSceneList(property.Value)) { error = "invalid-scope"; return false; } continue; }
                if (property.Name == "followScene") { if (property.Value.ValueKind is not (JsonValueKind.True or JsonValueKind.False)) { error = "invalid-scope"; return false; } continue; }
                // P3 final review I1: the row's rail position, an integer 0..65535 (GraphicsSceneTies.h kMaxTieOrder).
                if (property.Name == "tieOrder") { if (!Integer(property.Value, 0) || property.Value.GetDouble() > GraphicsSceneTieRules.MaxTieOrder) { error = "invalid-scope"; return false; } continue; }
                // P4 N3: members a group Show must not present: at most 32 distinct valid instance ids, only on the group trigger.
                if (property.Name == "excludeIds")
                {
                    if (action != "graphics.group.trigger" || property.Value.ValueKind != JsonValueKind.Array || property.Value.GetArrayLength() > GraphicsPlayoutService.CoreInstanceCap ||
                        property.Value.EnumerateArray().Any(item => item.ValueKind != JsonValueKind.String || !Id(item.GetString()!)) ||
                        property.Value.EnumerateArray().Select(item => item.GetString()).Distinct(StringComparer.Ordinal).Count() != property.Value.GetArrayLength()) { error = "invalid-group-trigger"; return false; }
                    continue;
                }
                if (property.Name == "tile") { if (property.Value.ValueKind is not (JsonValueKind.Object or JsonValueKind.Null)) { error = "invalid-tile-binding"; return false; } continue; }
                if (property.Name == "whileUndrawn") { if (property.Value.ValueKind is not (JsonValueKind.True or JsonValueKind.False) || action != "graphics.instance.update") return false; continue; }
                if (property.Name == "suppressEntries") { if (property.Value.ValueKind is not (JsonValueKind.True or JsonValueKind.False)) { error = "invalid-cut-ties"; return false; } continue; }
                if(property.Name is "includeThumbnails" or "rideTake" or "stack" or "lowerThirdSuspendsTileNames") {if(property.Value.ValueKind is not (JsonValueKind.True or JsonValueKind.False)) return false;continue;}
                if (property.Name == "retainSubjects")
                {
                    // Row thumbnails prune-only form (final review I1): the rows the shell still shows, at most 32 ids (rows and people), nothing else.
                    if (action != GraphicsCommandGateway.ThumbnailAction || property.Value.ValueKind != JsonValueKind.Array || property.Value.GetArrayLength() > GraphicsRowThumbnails.MaxRows + GraphicsRowThumbnails.MaxPeople ||
                        property.Value.EnumerateArray().Any(item => item.ValueKind != JsonValueKind.String || !Id(item.GetString()!)) ||
                        body.TryGetProperty("subjectId", out _) || body.TryGetProperty("templateId", out _)) { error = "invalid-thumbnail-retain"; return false; }
                    continue;
                }
                // #1420 Task 9: a pack id or null (none); the core refuses an id that names no installed pack.
                if (property.Name == "motionStyle") { if (property.Value.ValueKind != JsonValueKind.Null && (property.Value.ValueKind != JsonValueKind.String || !Id(property.Value.GetString()!))) { error = "invalid-motion-style"; return false; } continue; }
                if (property.Name is "fields" or "style" or "palette" or "animations" or "binding" or "placement" or "configuration" or "image") continue;
                if (property.Name == "manifest")
                {
                    if (property.Value.ValueKind != JsonValueKind.String || string.IsNullOrEmpty(property.Value.GetString()) ||
                        Encoding.UTF8.GetByteCount(property.Value.GetString()!) > 256 * 1024) return false;
                    continue;
                }
                if (property.Name is "rackOrder" or "schemaVersion" or "expectedRevision" or "expectedClockRevision" or "expectedAutomationRevision" or "expectedActivationRevision" or "templateVersion")
                {
                    if (!Integer(property.Value, 0)) return false;
                }
                else if (property.Value.ValueKind != JsonValueKind.String || Encoding.UTF8.GetByteCount(property.Value.GetString()!) > (property.Name is "packagePath" or "packageRoot" ? 2048 : 256) || property.Value.GetString()!.Contains('\0'))
                    return false;
            }
            if (body.TryGetProperty("cueOwner", out var cueOwner) &&
                (!Id(cueOwner.GetString()!) || (action == "graphics.instance.trigger" && Text(body, "action") != "uncue")))
                return false;
            var libraryAction = action.StartsWith("graphics.automation.",StringComparison.Ordinal) || action=="graphics.authority.set" || action=="graphics.slots.configure" || action=="graphics.cut.ties" || action=="graphics.group.trigger" || action.StartsWith("graphics.template.", StringComparison.Ordinal);
            if(action=="graphics.automation.control" && (Text(body,"action") is "arm" or "enable-automatic") &&
                (!body.TryGetProperty("expectedAutomationRevision",out var armRevision) || !Integer(armRevision,1) || !body.TryGetProperty("expectedActivationRevision",out var activationRevision) || !Integer(activationRevision,1) || Text(body,"mode") is not ("automatic" or "rehearsal"))) return false;
            if(action=="graphics.automation.control" && Text(body,"action")=="enable-automatic" && Text(body,"mode")!="automatic") return false;
            if(action=="graphics.automation.configure") {
                if(!body.TryGetProperty("expectedAutomationRevision",out var ar) || !Integer(ar,1) || !body.TryGetProperty("configuration",out var config) || !ValidAutomationConfiguration(config)) return false;
            }
            if(action=="graphics.automation.control" && (Text(body,"action") is not ("set-mode" or "arm" or "enable-automatic" or "disarm" or "hold" or "resume" or "hide-automatic") ||
                (Text(body,"action")=="set-mode" && Text(body,"mode") is not ("manual" or "suggest" or "rehearsal" or "automatic")))) return false;
            if(action=="graphics.authority.set" && Text(body,"authority")=="legacy") {error=GraphicsCommandGateway.LegacyAuthorityRetired;return false;}
            if(action=="graphics.authority.set" && (Text(body,"family") is not ("lower-third" or "bug") || Text(body,"authority")!="instances")) return false;
            if (action == "graphics.template.install") {
                var manifest = body.TryGetProperty("manifest", out _); var path = body.TryGetProperty("packagePath", out var archive);
                if (manifest == path || (path && (string.IsNullOrWhiteSpace(archive.GetString()) || body.TryGetProperty("packageRoot", out _)))) return false;
            }
            if (action == "graphics.template.remove" && (!GraphicsDesignIds.IsNativeId(Text(body, "templateId")) ||
                !body.TryGetProperty("templateVersion", out var removeVersion) || !Integer(removeVersion, 1) || removeVersion.GetDouble() > int.MaxValue)) return false;
            if (!libraryAction && action != "graphics.program.clear" && (!body.TryGetProperty("instanceId", out var instanceId) || !Id(instanceId.GetString()!))) return false;
            if (!libraryAction && action is not ("graphics.instance.create" or "graphics.program.clear") &&
                (!body.TryGetProperty("expectedRevision", out var revision) || !Integer(revision, 1))) return false;
            if (action == "graphics.instance.create")
            {
                if (!(Template(Text(body, "templateId")) && Number(body, "templateVersion") == 1) &&
                    // F.0 fix I1: installed means the core lists it now (the summary), whether or not its full row has been fetched.
                    !observed.TemplateSummary.Any(t => t.TemplateId == Text(body, "templateId") && t.TemplateVersion == Number(body, "templateVersion") && t.Runtime == "declarative")) return false;
                if (!TieScopeValid(body, Text(body, "scope"))) return false;
            }
            if (action == "graphics.instance.update" && (body.TryGetProperty("scope", out _) || body.TryGetProperty("sceneId", out _) || body.TryGetProperty("sceneIds", out _) ||
                body.TryGetProperty("exceptSceneIds", out _) || body.TryGetProperty("followScene", out _) || body.TryGetProperty("tieOrder", out _)))
            {
                // The tie-metadata form (P3) fully replaces the tie fields; the core refuses it mixed with anything else.
                var scope = body.TryGetProperty("scope", out _) ? Text(body, "scope") : observed.Instances.FirstOrDefault(i => i.InstanceId == Text(body, "instanceId"))?.Scope ?? "";
                if (!TieScopeValid(body, scope)) return false;
            }
            if (action == "graphics.group.trigger" && (body.TryGetProperty("instanceId", out _) || body.TryGetProperty("expectedRevision", out _) || Text(body, "slotGroup").Length == 0 ||
                Text(body, "action") is not ("show" or "hide" or "hold" or "follow") || (Text(body, "action") is "hold" or "follow" && body.TryGetProperty("excludeIds", out _)))) { error = "invalid-group-trigger"; return false; }
            if (action == "graphics.cut.ties" && (!body.TryGetProperty("sceneId", out var cutScene) || cutScene.ValueKind != JsonValueKind.String || !body.TryGetProperty("suppressEntries", out var suppress) ||
                (cutScene.GetString()!.Length == 0 && suppress.ValueKind == JsonValueKind.True))) { error = "invalid-cut-ties"; return false; }
            if (action == "graphics.slots.configure" && (!body.TryGetProperty("replaceTiming", out _) || !body.TryGetProperty("lowerThirdSuspendsTileNames", out _))) { error = "invalid-slot-settings"; return false; }
            if (action == "graphics.instance.update" && Text(body, "target") is not ("cue" or "program")) return false;
            if (action == "graphics.instance.trigger" && Text(body, "action") is not ("show" or "hide" or "clear" or "uncue" or "pause" or "resume" or "restart")) return false;
            if (action == "graphics.instance.trigger" && body.TryGetProperty("target", out _) &&
                (Text(body, "target") != "cue" || Text(body, "action") != "show")) return false;
            if (action == "graphics.program.clear" && Text(body, "channel") != "all") return false;
            if(body.TryGetProperty("image",out var image) && image.ValueKind!=JsonValueKind.Null) {
                if(image.ValueKind!=JsonValueKind.Object || image.EnumerateObject().Count()!=3 || !image.TryGetProperty("templateId",out var imageId) || imageId.ValueKind!=JsonValueKind.String ||
                    !image.TryGetProperty("templateVersion",out var imageVersion) || !Integer(imageVersion,1) || imageVersion.GetDouble()>int.MaxValue ||
                    !image.TryGetProperty("assetId",out var asset) || asset.ValueKind!=JsonValueKind.String) return false;
                var package=observed.Templates.FirstOrDefault(t=>t.TemplateId==imageId.GetString() && t.TemplateVersion==imageVersion.GetDouble());
                // F.0 fix I1: listed but not fetched yet: say so rather than call the package unavailable.
                if(package is null && observed.TemplateSummary.Any(t=>t.TemplateId==imageId.GetString() && t.TemplateVersion==imageVersion.GetDouble())) {error=GraphicsShowFileWords.CatalogLoading;return false;}
                if(package?.Definition is not { } definition || !definition.TryGetProperty("assets",out var assets) || !assets.EnumerateArray().Any(a=>a.GetProperty("id").GetString()==asset.GetString())) {error="graphics-image-package-unavailable";return false;}
            }
            if (body.TryGetProperty("binding", out var binding))
            {
                if (binding.ValueKind == JsonValueKind.Null)
                {
                    if (Text(body, "sourceId").Length != 0) return false;
                }
                else
                {
                    if (!SourceInstanceIdentityContract.Validate(binding)) { error = "invalid-source-binding"; return false; }
                    var bindingNames = new HashSet<string>(StringComparer.Ordinal);
                    foreach (var value in binding.EnumerateObject())
                        if (!bindingNames.Add(value.Name) || value.Name is not ("sourceId" or "instanceId" or "processEpoch" or "generation") ||
                            (value.Value.ValueKind == JsonValueKind.String && Encoding.UTF8.GetByteCount(value.Value.GetString()!) > 512)) return false;
                    if (body.TryGetProperty("sourceId", out _) && Text(body, "sourceId") != Text(binding, "sourceId")) return false;
                }
            }
            else if (body.TryGetProperty("sourceId", out _) && Text(body, "sourceId").Length != 0 &&
                observed.Instances.FirstOrDefault(i => i.InstanceId == Text(body, "instanceId"))?.Binding?.SourceId != Text(body, "sourceId"))
            { error = "source-binding-required"; return false; }
            if (action == "graphics.clock.control") {
                var operation = Text(body,"action");
                if (operation is not ("configure" or "start" or "pause" or "resume" or "reset")) return false;
                if (operation == "configure") {
                    if(!body.TryGetProperty("expectedClockRevision",out var clockRevision) || !Integer(clockRevision,1)) return false;
                    if (!body.TryGetProperty("configuration",out var config) || config.ValueKind != JsonValueKind.Object || config.EnumerateObject().Count() is <6 or >8 ||
                        config.EnumerateObject().Select(p=>p.Name).Distinct(StringComparer.Ordinal).Count()!=config.EnumerateObject().Count() ||
                        config.EnumerateObject().Any(p=>p.Name is not ("mode" or "zone" or "format" or "finish" or "offsetMinutes" or "durationSeconds" or "restoreRemainingSeconds" or "restoreRunning")) ||
                        new[] { "mode","zone","format","finish","offsetMinutes","durationSeconds" }.Any(key=>!config.TryGetProperty(key,out _)) ||
                        (config.TryGetProperty("restoreRunning", out var running) && (running.ValueKind is not (JsonValueKind.True or JsonValueKind.False) || running.GetBoolean() && (Text(config,"mode") != "countdown" || !config.TryGetProperty("restoreRemainingSeconds", out var remaining) || remaining.ValueKind != JsonValueKind.Number))) ||
                        config.Deserialize<NativeGraphicsClockConfiguration>(JsonOptions)?.IsValid!=true) return false;
                } else if (body.TryGetProperty("configuration",out _)) return false;
            }
            if (body.TryGetProperty("placement", out var placement) && placement.ValueKind != JsonValueKind.Null)
            {
                if (placement.ValueKind != JsonValueKind.Object || placement.EnumerateObject().Count() != 4 ||
                    placement.EnumerateObject().Select(p => p.Name).Distinct(StringComparer.Ordinal).Count() != 4 ||
                    placement.EnumerateObject().Any(p => p.Name is not ("anchor" or "x" or "y" or "scale")) ||
                    placement.Deserialize<NativeGraphicsPlacement>(JsonOptions)?.IsValid != true) return false;
            }
            if (body.TryGetProperty("animations", out var animations) && !ValidAnimations(animations)) return false;
            if (body.TryGetProperty("palette", out var palette) && !ValidPalette(palette)) { error = "invalid-graphics-palette"; return false; }
            if (body.TryGetProperty("fields", out var fields))
            {
                if (fields.ValueKind != JsonValueKind.Object) return false;
                var instance = observed.Instances.FirstOrDefault(i => i.InstanceId == Text(body, "instanceId"));
                var fieldsTemplateId = NamesItsTemplate(action) ? Text(body, "templateId") : instance?.TemplateId;
                double? fieldsVersion = body.TryGetProperty("templateVersion",out _) ? Number(body,"templateVersion") : instance?.TemplateVersion;
                var template = observed.Templates.FirstOrDefault(t => t.TemplateId == fieldsTemplateId && t.TemplateVersion == fieldsVersion);
                // F.0 fix I1: a declarative template the core lists whose full row is still being fetched: the field names and values go
                // to the core, whose validation is authoritative, instead of being refused here as compatibility fields.
                var unfetched = template is null && observed.TemplateSummary.Any(t => t.TemplateId == fieldsTemplateId && t.TemplateVersion == fieldsVersion && t.Runtime == "declarative");
                var fieldNames = new HashSet<string>(StringComparer.Ordinal);
                foreach (var field in fields.EnumerateObject())
                {
                    if (!fieldNames.Add(field.Name)) return false;
                    if (unfetched) continue;
                    if (template?.Runtime == "declarative")
                    {
                        var descriptor = template.Fields.FirstOrDefault(f => f.Id == field.Name);
                        if (descriptor is null || !ValidField(field.Value, descriptor)) return false;
                    }
                    else if (field.Value.ValueKind != JsonValueKind.String || field.Name is not ("name" or "title") ||
                        Encoding.UTF8.GetByteCount(field.Value.GetString()!) > (field.Name == "name" ? 256 : 512)) return false;
                }
            }
            if (body.TryGetProperty("style", out var style))
            {
                if (style.ValueKind != JsonValueKind.Object) return false;
                var templateId = NamesItsTemplate(action) ? Text(body, "templateId") :
                    observed.Instances.FirstOrDefault(i => i.InstanceId == Text(body, "instanceId"))?.TemplateId;
                var declarative = observed.TemplateSummary.Any(t => t.TemplateId == templateId && t.Runtime == "declarative");
                var current = observed.Instances.FirstOrDefault(i => i.InstanceId == Text(body, "instanceId"))?.Style
                    ?? LowerThirdAppearance.FromPreset(Text(body, "templateId"));
                var merged = JsonSerializer.SerializeToElement(current, JsonOptions).EnumerateObject()
                    .ToDictionary(p => p.Name, p => p.Value.Clone(), StringComparer.Ordinal);
                var styleNames = new HashSet<string>(StringComparer.Ordinal);
                foreach (var value in style.EnumerateObject())
                {
                    if (!styleNames.Add(value.Name)) return false;
                    if (declarative && value.Name is not ("version" or "anchor" or "fontFamily" or "nameColor" or "titleColor" or
                        "backgroundColor" or "accentColor" or "backgroundOpacity" or "safeOffsetX" or "safeOffsetY")) return false;
                    if (StyleStrings.Contains(value.Name)) { if (value.Value.ValueKind != JsonValueKind.String) return false; }
                    else if (StyleNumbers.Contains(value.Name)) { if (!value.Value.TryGetDouble(out var number) || !double.IsFinite(number)) return false; }
                    else if (value.Name == "showLogo") { if (value.Value.ValueKind is not (JsonValueKind.True or JsonValueKind.False)) return false; }
                    else if (value.Name != "version" || !Integer(value.Value, 1) || value.Value.GetDouble() != 1) return false;
                    merged[value.Name] = value.Name == "version" ? JsonSerializer.SerializeToElement(1) : value.Value.Clone();
                }
                if (JsonSerializer.Deserialize<LowerThirdAppearance>(JsonSerializer.Serialize(merged), JsonOptions)?.IsValid != true) return false;
            }
            command = new NativeMediaCoreCommand
            {
                Type = action.Replace('.', '-'),
                ExtensionData = new Dictionary<string, JsonElement> { ["graphics"] = body.Clone() }
            };
            error = "";
            return true;
        }
        catch (JsonException) { return false; }
        catch (InvalidOperationException) { return false; }
    }

    /// <summary>Actions that carry their own template id (there is no instance to read it from).</summary>
    private static bool NamesItsTemplate(string action) => action is "graphics.instance.create" or "graphics.template.thumbnail";

    /// <summary>At most 16 unique, non-empty ids of 256 bytes or fewer with no NUL (P3 wire).</summary>
    private static bool ValidSceneList(JsonElement list)
    {
        if (list.ValueKind != JsonValueKind.Array || list.GetArrayLength() > GraphicsSceneTies.MaxScenes) return false;
        var seen = new HashSet<string>(StringComparer.Ordinal);
        foreach (var item in list.EnumerateArray())
            if (item.ValueKind != JsonValueKind.String || item.GetString() is not { Length: > 0 } id || Encoding.UTF8.GetByteCount(id) > 256 || id.Contains('\0') || !seen.Add(id)) return false;
        return true;
    }

    /// <summary>The core's scope rules: scene needs a sceneId or sceneIds (not both); global takes neither and may list except scenes; a global
    /// row may also follow scenes (solo names S12: every scene but its exceptions).</summary>
    private static bool TieScopeValid(JsonElement body, string scope)
    {
        if (scope is not ("global" or "scene")) return false;
        var single = Text(body, "sceneId").Length != 0;
        var many = body.TryGetProperty("sceneIds", out var ids) && ids.ValueKind == JsonValueKind.Array && ids.GetArrayLength() > 0;
        return !(scope == "scene" ? single == many : single || many);
    }

    private static string Text(JsonElement value, string key) => value.TryGetProperty(key, out var item) && item.ValueKind == JsonValueKind.String ? item.GetString()! : "";
    internal static bool ValidField(JsonElement value, NativeGraphicsTemplateField field)
    {
        if (field.Choices.Count != 0 && !field.Choices.Any(choice => JsonElement.DeepEquals(value, choice))) return false;
        return field.Type switch
        {
            "string" => value.ValueKind == JsonValueKind.String && Encoding.UTF8.GetByteCount(value.GetString()!) <= (field.MaxLength ?? 512),
            "color" => value.ValueKind == JsonValueKind.String && value.GetString() is { } color &&
                color.Length is 7 or 9 && color[0] == '#' && color.AsSpan(1).IndexOfAnyExcept("0123456789abcdefABCDEF") < 0,
            "image" => value.ValueKind == JsonValueKind.String && (value.GetString() == "" || Id(value.GetString()!)),
            "number" => value.ValueKind == JsonValueKind.Number && value.TryGetDouble(out var number) && double.IsFinite(number) &&
                number >= (field.Minimum ?? -1e9) && number <= (field.Maximum ?? 1e9),
            "boolean" => value.ValueKind is JsonValueKind.True or JsonValueKind.False,
            _ => false
        };
    }
    private static bool ValidAutomationConfiguration(JsonElement config)
    {
        if(config.ValueKind!=JsonValueKind.Object || config.EnumerateObject().Count()>2 || config.EnumerateObject().Any(p=>p.Name is not ("rules" or "sourceTexts")) || !config.TryGetProperty("rules",out var rules) || rules.ValueKind!=JsonValueKind.Array || rules.GetArrayLength()>8) return false;
        var ids=new HashSet<string>(StringComparer.Ordinal);var targets=new HashSet<string>(StringComparer.Ordinal);
        foreach(var rule in rules.EnumerateArray()) {
            if(rule.ValueKind!=JsonValueKind.Object || rule.EnumerateObject().Any(p=>p.Name is not ("id" or "instanceId" or "enabled" or "sceneId" or "sourceId" or "dwellMs" or "durationMs" or "cooldownMs" or "suppressScreenShare"))) return false;
            var value=JsonSerializer.Deserialize<GraphicsAutomationRule>(rule,JsonOptions);if(value?.IsValid!=true || !ids.Add(value.Id)||!targets.Add(value.InstanceId)) return false;
        }
        if(config.TryGetProperty("sourceTexts",out var texts)) {
            if(texts.ValueKind!=JsonValueKind.Object || texts.EnumerateObject().Count()>32 || Encoding.UTF8.GetByteCount(texts.GetRawText())>32768) return false;
            foreach(var text in texts.EnumerateObject()) {
                if(text.Name.Length is <1 or >256 || text.Value.ValueKind!=JsonValueKind.Object || text.Value.EnumerateObject().Any(p=>p.Name is not ("binding" or "name" or "secondary")) ||
                    !text.Value.TryGetProperty("binding",out var binding) || !SourceInstanceIdentityContract.Validate(binding) || Text(binding,"sourceId")!=text.Name) return false;
                foreach(var property in text.Value.EnumerateObject().Where(p=>p.Name!="binding")) if(property.Value.ValueKind!=JsonValueKind.String || Encoding.UTF8.GetByteCount(property.Value.GetString()!)>(property.Name=="name"?256:512) || (property.Name=="name"&&property.Value.GetString()=="")) return false;
            }
        }
        return true;
    }
    /// <summary>The resolved show palette: null, or known colour tokens to #RRGGBBAA (graphics styles slice 1).</summary>
    internal static bool ValidPalette(JsonElement palette)
    {
        if (palette.ValueKind == JsonValueKind.Null) return true;
        if (palette.ValueKind != JsonValueKind.Object) return false;
        var names = new HashSet<string>(StringComparer.Ordinal);
        foreach (var token in palette.EnumerateObject())
            if (!names.Add(token.Name) || !GraphicsPalette.Tokens.Contains(token.Name, StringComparer.Ordinal) ||
                token.Value.ValueKind != JsonValueKind.String || !GraphicsPalette.IsColor(token.Value.GetString())) return false;
        return true;
    }
    private static bool ValidAnimations(JsonElement animations)
    {
        if (animations.ValueKind != JsonValueKind.Object) return false;
        var phases = new HashSet<string>(StringComparer.Ordinal);
        foreach (var phase in animations.EnumerateObject())
        {
            if (!phases.Add(phase.Name)) return false;
            if (phase.Name == "layers")
            {
                if (phase.Value.ValueKind != JsonValueKind.String || phase.Value.GetString() is not ("own" or "whole")) return false;
                continue;
            }
            if (phase.Name == "speed")
            {
                if (!phase.Value.TryGetDouble(out var speed) || !GraphicsPlaylistRow.ValidSpeed(speed)) return false;
                continue;
            }
            if (phase.Name is not ("in" or "out") || phase.Value.ValueKind != JsonValueKind.Object) return false;
            var names = new HashSet<string>(StringComparer.Ordinal);
            foreach (var item in phase.Value.EnumerateObject())
            {
                if (!names.Add(item.Name)) return false;
                if (item.Name == "durationMs")
                {
                    if (!item.Value.TryGetDouble(out var ms) || !double.IsFinite(ms) || ms < 0 || ms > 3000) return false;
                }
                else
                {
                    if (item.Value.ValueKind != JsonValueKind.String) return false;
                    var text = item.Value.GetString();
                    if (item.Name == "type") { if (text is not ("none" or "fade" or "slide")) return false; }
                    else if (item.Name == "direction") { if (text is not ("left" or "right" or "up" or "down")) return false; }
                    else if (item.Name == "easing") { if (text is not ("linear" or "ease-in" or "ease-out" or "ease-in-out" or "expo-out" or "quint-out" or "back-out")) return false; }
                    else return false;
                }
            }
        }
        return true;
    }
    private static double Number(JsonElement value, string key) => value.TryGetProperty(key, out var item) && item.ValueKind == JsonValueKind.Number && item.TryGetDouble(out var number) ? number : -1;
    private static bool Integer(JsonElement value, double minimum) => value.ValueKind == JsonValueKind.Number && value.TryGetDouble(out var number) &&
        double.IsFinite(number) && Math.Truncate(number) == number && number >= minimum && number <= 9007199254740991d;
    private static bool Id(string value) => value.Length is > 0 and <= 64 && value[0] is >= 'a' and <= 'z' &&
        value.All(c => c is >= 'a' and <= 'z' or >= '0' and <= '9' or '-');
    private static bool Template(string value) => value is "compact-solid" or "minimal-accent" or "broadcast";
}
