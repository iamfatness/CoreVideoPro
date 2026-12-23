using CoreVideoPro.Licensing;
using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

// Constructed as the argument to StudioViewModel's delegating constructor, before
// its constructor body attaches callbacks that can launch the native process.
public sealed class StudioStartupBootstrap
{
    private StudioStartupBootstrap(IProductionOutputPreferencesStore store, LaunchLicence licence, MediaCoreBridgeService bridge,
        ProductionPreferencesLoadResult loaded, Exception? loadError)
    {
        Store = store;
        Licence = licence;
        Bridge = bridge;
        Loaded = loaded;
        LoadError = loadError;
        ProgramBufferFrames = ProgramBufferPreference.Normalize(loaded.Preferences?.ProgramBufferFrames ?? ProgramBufferPreference.DefaultFrames);
        Bridge.ConfigureProgramBufferFrames(ProgramBufferFrames);
    }

    public IProductionOutputPreferencesStore Store { get; }

    /// <summary>
    /// The licence this process runs with (platform phase 2, Task 9), decided once at launch by <c>LicenceService.DecideLaunchAsync</c>
    /// in the app and <see cref="LaunchLicence.NotEnforced"/> in every <c>--verify-*</c> probe (they never open the account). A trial
    /// launches the core with the output watermark.
    /// </summary>
    public LaunchLicence Licence { get; }
    public MediaCoreBridgeService Bridge { get; }
    public ProductionPreferencesLoadResult Loaded { get; }
    public Exception? LoadError { get; }
    public int ProgramBufferFrames { get; }
    public bool StartInteractiveServices { get; private set; } = true;
    public bool AllowMediaCore { get; private set; } = true;

    public static StudioStartupBootstrap Create(IProductionOutputPreferencesStore store, LaunchLicence licence, MediaCoreBridgeService? bridge = null,bool startInteractiveServices=true, bool allowMediaCore=false)
    {
        ProductionPreferencesLoadResult loaded;
        Exception? error = null;
        try
        {
            loaded = store is FileProductionOutputPreferencesStore fileStore ? fileStore.LoadWithResult()
                : new ProductionPreferencesLoadResult(ProductionPreferencesLoadStatus.Loaded, store.Load());
        }
        catch (Exception ex)
        {
            error = ex;
            loaded = new ProductionPreferencesLoadResult(ProductionPreferencesLoadStatus.Unreadable, null);
        }
        ArgumentNullException.ThrowIfNull(licence);
        return new StudioStartupBootstrap(store, licence, bridge ?? EngineHostBootstrap.CreateBridge(startInteractiveServices, outputWatermark: licence.OutputWatermark), loaded, error) {StartInteractiveServices=startInteractiveServices, AllowMediaCore=startInteractiveServices || allowMediaCore};
    }

    public void Restore(Action<ProductionOutputPreferences> apply)
    {
        if (Loaded.Preferences is { } preferences) apply(preferences);
    }
}
