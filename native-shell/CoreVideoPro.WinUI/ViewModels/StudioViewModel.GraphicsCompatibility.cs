using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.WinUI.ViewModels;

public sealed partial class StudioViewModel
{
    private bool _lastManagedGraphicsAuthority,_lastManagedGraphicsVisible,_lastManagedGraphicsAutomation;
    private void ObserveGraphicsState(NativeGraphicsState? state)
    {
        _graphicsWorkspace?.Observe(state);
        ObserveGraphicsPlayout(state);
        ResyncGraphicsDesigns(state);
        var authority=state?.FamilyAuthorities.GetValueOrDefault("lower-third")=="instances";
        var visible=authority && ManagedLowerThirdVisible;
        var authorityChanged=authority!=_lastManagedGraphicsAuthority;
        if(authority!=_lastManagedGraphicsAuthority) {_lastManagedGraphicsAuthority=authority;OnPropertyChanged(nameof(ManagedLowerThirdAuthority));}
        if(visible!=_lastManagedGraphicsVisible) {_lastManagedGraphicsVisible=visible;OnPropertyChanged(nameof(ManagedLowerThirdVisible));}
        var automatic=CoreVideoPro.MediaCore.Services.GraphicsCompatibilityPolicy.AutomationEnabled(state);
        if(authorityChanged || automatic!=_lastManagedGraphicsAutomation) {
            _lastManagedGraphicsAutomation=automatic;OnPropertyChanged(nameof(AutomationLowerThirdsEnabled));OnPropertyChanged(nameof(AutomationOverlayPolicySummary));
        }
        if(authority) ProgramLowerThirdEnabled=visible;
        EnsureInstancesLowerThirdAuthority(state);
    }

    // ---- P1 Task 10 (#1166): instances are the only lower-third authority ----------------------
    private string _lowerThirdAuthorityEpoch="",_lowerThirdAuthorityFailureLogged="";
    private DateTime _lowerThirdAuthorityAttemptUtc;
    private bool _lowerThirdAuthorityPending;
    /// <summary>How often a refused adoption is retried while the core still reports the legacy authority.</summary>
    internal static readonly TimeSpan LowerThirdAuthorityRetry=TimeSpan.FromSeconds(5);
    /// <summary>On core ready (the first native graphics state of each core epoch) select the instances authority
    /// for lower thirds, unconditionally. The legacy key was retired in 1.3; a core that comes up on (or a previous
    /// session left) the legacy authority would otherwise keep rendering the old keyer on Program.</summary>
    private void EnsureInstancesLowerThirdAuthority(NativeGraphicsState? state)
    {
        if(state is not {SchemaVersion:1} || string.IsNullOrEmpty(state.CoreEpoch) || _lowerThirdAuthorityPending) return;
        if(state.FamilyAuthorities.GetValueOrDefault("lower-third")=="instances") {_lowerThirdAuthorityEpoch=state.CoreEpoch;return;}
        var now=DateTime.UtcNow;
        if(_lowerThirdAuthorityEpoch==state.CoreEpoch && now-_lowerThirdAuthorityAttemptUtc<LowerThirdAuthorityRetry) return;
        _lowerThirdAuthorityEpoch=state.CoreEpoch;_lowerThirdAuthorityAttemptUtc=now;_lowerThirdAuthorityPending=true;
        _=AdoptInstancesLowerThirdAuthorityAsync(state.CoreEpoch);
    }
    private async Task AdoptInstancesLowerThirdAuthorityAsync(string epoch)
    {
        try {
            var body=new Dictionary<string,object?> {["schemaVersion"]=1,["clientId"]="lower-third-authority",["requestId"]="authority-"+Guid.NewGuid().ToString("N"),
                ["coreEpoch"]=epoch,["family"]="lower-third",["authority"]="instances"};
            var result=await InvokeGraphicsActionAsync("graphics.authority.set",JsonSerializer.Serialize(body,new JsonSerializerOptions(JsonSerializerDefaults.Web)));
            if(result.Accepted) LaunchLog.Write($"graphics: lower-third authority set to instances (core epoch {epoch}).");
            else if(_lowerThirdAuthorityFailureLogged!=epoch) {_lowerThirdAuthorityFailureLogged=epoch;LaunchLog.Write($"graphics: lower-third instances authority refused (core epoch {epoch}): {result.Reason}; retrying.");}
        }
        catch(Exception ex) when(ex is not OutOfMemoryException) {LaunchLog.Write($"graphics: lower-third instances authority failed: {ex.Message}");}
        finally {_lowerThirdAuthorityPending=false;}
    }
    public async Task<NativeGraphicsOperationResult> ApplyManagedGraphicsAutomationAsync(bool enabled)
    {
        var result=await CoreVideoPro.MediaCore.Services.GraphicsCompatibilityPolicy.SetAutomationEnabledAsync(GraphicsWorkspace,enabled);
        CommandStatus=result.Reason;OnPropertyChanged(nameof(AutomationLowerThirdsEnabled));OnPropertyChanged(nameof(AutomationOverlayPolicySummary));return result;
    }
    public Task<bool> SaveGraphicsCueAsync(string name)=>GraphicsLibrary.SaveCueAsync(name,
        JsonSerializer.SerializeToElement(new {names=_sourceDisplayNames,secondaryLines=_sourceSecondaryLines}),JsonSerializer.SerializeToElement(BrandKit));
    public async Task<bool> CopyLegacyGraphicsToLibraryAsync()
    {
        var source=ResolveProgramLowerThirdSource(ProgramSceneRoutes);
        var appearance=Overlays.AppliedAppearance;
        var draft=new NativeGraphicsDraft(appearance.Preset,1,JsonSerializer.SerializeToElement(new {name=source?.SourceName ?? "Example guest",title=source is null?"":Services.SourceLowerThirdText.Preview(source.Title,source.Org)}),appearance,
            new() {In=new() {Type="slide",Direction="down",DurationMs=NormalizeLowerThirdTimingMs(LowerThirdBuildInMs),Easing="ease-out"},Out=new() {Type="slide",Direction="down",DurationMs=NormalizeLowerThirdTimingMs(LowerThirdBuildOutMs),Easing="ease-in"}});
        var logo=appearance.ShowLogo?BrandKit.LogoAssetPath ?? "":"";
        if(logo.Length>0) {
            var reference=await GraphicsWorkspace.ImportImageAsync(logo);if(reference is null) {CommandStatus=GraphicsWorkspace.ImportStatus;return false;}
            draft=draft with {Image=reference};
        }
        return await GraphicsLibrary.ImportLegacyAsync(draft,source?.SourceId ?? "",JsonSerializer.SerializeToElement(new {names=_sourceDisplayNames,secondaryLines=_sourceSecondaryLines}),
            JsonSerializer.SerializeToElement(BrandKit),Overlays.LowerThirdPresets,appearance.ShowLogo?BrandKit.LogoAssetPath ?? "":"");
    }
    public bool ManagedLowerThirdAuthority => _bridge.LastSnapshot?.Graphics?.FamilyAuthorities.GetValueOrDefault("lower-third")=="instances";
    private IEnumerable<NativeGraphicsInstance> ManagedLowerThirds => CoreVideoPro.MediaCore.Services.GraphicsCompatibilityPolicy.LowerThirdsForScene(_bridge.LastSnapshot?.Graphics,ActiveSceneId);
    public bool ManagedLowerThirdVisible => ManagedLowerThirds.Any(i=>i.ProgramRevision>0 && i.Visibility is not ("hidden" or "building-out"));
}
