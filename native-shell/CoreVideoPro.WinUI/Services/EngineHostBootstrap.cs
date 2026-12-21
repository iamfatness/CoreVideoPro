using CoreVideoPro.MediaCore.Services;

namespace CoreVideoPro.WinUI.Services;

public static class EngineHostBootstrap
{
    /// <param name="outputWatermark">Platform phase 2 (contract P2): launch the core with the trial output watermark.
    /// L2: every caller passes false; the launch decision (L3) sets it. A trial launch always uses the direct core:
    /// the opt-in engine host has no watermark field, so a trial through it would start clean.</param>
    public static MediaCoreBridgeService CreateBridge(bool interactive, bool outputWatermark)
    {
        if (outputWatermark)
            return new MediaCoreBridgeService(new MediaCoreSupervisor(new MediaCoreSupervisorOptions { OutputWatermark = true }));
        if (!interactive || Environment.GetEnvironmentVariable("COREVIDEO_ENGINE_HOST") != "1")
            return new MediaCoreBridgeService();
        var executable = Environment.GetEnvironmentVariable("COREVIDEO_ENGINE_HOST_PATH")
            ?? Path.Combine(AppContext.BaseDirectory, "CoreVideoPro.EngineHost.exe");
        if (!File.Exists(executable)) throw new FileNotFoundException("Build/stage the opt-in EngineHost first.", executable);
        var native = MediaCorePaths.ResolveNativeCoreExecutable()
            ?? throw new FileNotFoundException("Native media core unavailable.");
        var profile = Environment.GetEnvironmentVariable("COREVIDEO_ENGINE_HOST_PROFILE") ?? "default";
        return new MediaCoreBridgeService(new MediaCoreSupervisor(new MediaCoreSupervisorOptions
        {
            EngineHost = new EngineHostClientOptions(Path.GetFullPath(executable), native, profile)
        }));
    }
}
