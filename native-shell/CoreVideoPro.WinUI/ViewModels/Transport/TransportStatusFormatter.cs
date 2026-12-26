using CoreVideoPro.MediaCore.Models;
using CoreVideoPro.WinUI.Models;

namespace CoreVideoPro.WinUI.ViewModels.Transport;

/// <summary>
/// Pure, side-effect-free transport status / rollback / validation helpers extracted
/// verbatim from <see cref="StudioViewModel"/> as PR1 of the StudioViewModel strangler
/// refactor. Move-only: every signature and body matches the original. StudioViewModel
/// keeps thin private forwarders so its internal call sites are unchanged; the WinUI.Tests
/// characterization suite now targets this class directly (that green run is the parity
/// proof).
/// </summary>
public static class TransportStatusFormatter
{
    public static bool ResolveStreamingStateAfterFailedRetry(bool requestedStarting) => false;

    public static string FormatStreamSyncRetryExhaustedStatus(bool requestedStarting) =>
        requestedStarting
            ? "Streaming start failed: Media core is busy applying changes. Wait a moment and try Stream again."
            : "Streaming stop failed: Media core is busy applying changes. Wait a moment and try Stream again.";

    /// <summary>The requested ids that belong to the stream. NDI is its own output: its senders
    /// never prove, fail or hold a stream start.</summary>
    private static IReadOnlyList<string> StreamDestinationsOnly(IReadOnlyList<string> requestedDestinations) =>
        requestedDestinations.Where(OutputDestinationKind.IsStream).ToList();

    public static bool IsStreamingStartProven(
        NativeMediaCoreStateSnapshot snapshot,
        IReadOnlyList<string> requestedDestinations)
    {
        requestedDestinations = StreamDestinationsOnly(requestedDestinations);
        if (requestedDestinations.Count == 0)
        {
            return false;
        }

        return requestedDestinations.All(destination =>
            snapshot.OutputSenderSession.Senders.Any(sender =>
                sender.Destination.Equals(destination, StringComparison.OrdinalIgnoreCase) &&
                sender.Status == "live") ||
            snapshot.OutputHealth.Any(item =>
                item.Destination.Equals(destination, StringComparison.OrdinalIgnoreCase) &&
                item.Status == "live"));
    }

    public static bool TryFormatStreamingStartNoSenderFailure(
        NativeMediaCoreStateSnapshot snapshot,
        IReadOnlyList<string> requestedDestinations,
        out string failureStatus)
    {
        failureStatus = string.Empty;
        requestedDestinations = StreamDestinationsOnly(requestedDestinations);
        if (requestedDestinations.Count == 0)
        {
            return false;
        }

        if (IsStreamingStartProven(snapshot, requestedDestinations))
        {
            return false;
        }

        // An accepted sender can take longer than the command's short observation
        // window to connect. Keep it armed without calling it proven/live.
        if (snapshot.OutputSenderSession.Senders.Any(sender =>
            requestedDestinations.Contains(sender.Destination, StringComparer.OrdinalIgnoreCase) &&
            sender.Status is "starting" or "live"))
        {
            return false;
        }

        var unavailableSender = snapshot.OutputSenderSession.Senders.FirstOrDefault(sender =>
            requestedDestinations.Any(destination => sender.Destination.Equals(destination, StringComparison.OrdinalIgnoreCase)) &&
            IsUnavailableOutputSenderWarning(sender));
        if (unavailableSender is not null)
        {
            var unavailableDetail = BuildOutputSenderFailureDetail(unavailableSender);
            failureStatus = FormatStreamingFailureStatus("start", new InvalidOperationException(unavailableDetail));
            return true;
        }

        var destinations = string.Join(", ", requestedDestinations.Select(destination => destination.ToUpperInvariant()));
        var ndiActive = snapshot.OutputSenderSession.Senders.Count(sender =>
            !OutputDestinationKind.IsStream(sender.Destination) && sender.Status is "live" or "starting" or "warning");
        var senderState = $"{snapshot.OutputSenderSession.Status}:{Math.Max(0, snapshot.OutputSenderSession.ActiveSenderCount - ndiActive)}";
        var detail = $"Selected stream destinations ({destinations}) did not arm a native output sender. Sender state {senderState}.";
        failureStatus = FormatStreamingFailureStatus("start", new InvalidOperationException(detail));
        return true;
    }

    private static bool IsUnavailableOutputSenderWarning(NativeMediaCoreOutputSender sender)
    {
        var detail = string.Join(
            " ",
            new[] { sender.LastResultCode, sender.Warning, sender.RuntimeDetail, sender.LastError }
                .Where(static part => !string.IsNullOrWhiteSpace(part)))
            .ToLowerInvariant();
        return detail.Contains("output-unavailable", StringComparison.Ordinal) ||
               detail.Contains("not available in this build", StringComparison.Ordinal) ||
               detail.Contains("runtime-missing", StringComparison.Ordinal) ||
               detail.Contains("libndi runtime", StringComparison.Ordinal) ||
               detail.Contains("no ndi sender module", StringComparison.Ordinal) ||
               detail.Contains("no srt sender module", StringComparison.Ordinal);
    }

    private static bool IsUnavailableOutputHealthWarning(NativeMediaCoreOutputHealth item)
    {
        var detail = item.Message?.ToLowerInvariant() ?? string.Empty;
        return detail.Contains("output-unavailable", StringComparison.Ordinal) ||
               detail.Contains("not available in this build", StringComparison.Ordinal) ||
               detail.Contains("runtime-missing", StringComparison.Ordinal) ||
               detail.Contains("libndi runtime", StringComparison.Ordinal) ||
               detail.Contains("no ndi sender module", StringComparison.Ordinal) ||
               detail.Contains("no srt sender module", StringComparison.Ordinal);
    }

    public static bool ResolveRecordingStateAfterFailedRetry(bool requestedStarting) => !requestedStarting;

    public static string FormatRecordingSyncRetryExhaustedStatus(bool requestedStarting) =>
        requestedStarting
            ? "Recording start failed: Media core is busy applying changes. Wait a moment and try Record again."
            : "Recording stop failed: Media core is busy applying changes. Wait a moment and try Record again.";

    public static bool TryFormatRecordingStartHealthFailure(NativeMediaCoreStateSnapshot snapshot, out string failureStatus)
    {
        if (snapshot.Recording?.Lifecycle is { State: "failed" } lifecycle)
        {
            failureStatus = FormatRecordingFailureStatus("start", new InvalidOperationException(lifecycle.Error ?? "Recording writer failed."));
            return true;
        }
        var detail = snapshot.OutputHealth
            .Where(item =>
                item.Status == "failed" &&
                item.Destination.Equals("recording", StringComparison.OrdinalIgnoreCase))
            .Select(item => item.Message)
            .FirstOrDefault(static item => !string.IsNullOrWhiteSpace(item));

        // Capacity/fallback notices are warnings, not failed starts. Cancelling here
        // can stop asynchronous writers before their first sample. Keep warnings in
        // the read model; measured loss still fails delivery qualification.
        detail ??= snapshot.Recording is { Active: true, Status: "failed" } recording
            ? recording.Error ?? recording.Warning
            : null;

        if (string.IsNullOrWhiteSpace(detail))
        {
            failureStatus = string.Empty;
            return false;
        }

        failureStatus = FormatRecordingFailureStatus("start", new InvalidOperationException(detail));
        return true;
    }

    public static bool TryFormatStreamingStartHealthFailure(NativeMediaCoreStateSnapshot snapshot, out string failureStatus)
    {
        // Failure of one destination must not stop another healthy output. Individual
        // sender errors remain in the snapshot and output-health readouts. Only stream
        // senders count: NDI is its own output and neither holds nor fails a stream start.
        var streamSenders = snapshot.OutputSenderSession.Senders
            .Where(static sender => OutputDestinationKind.IsStream(sender.Destination))
            .ToList();
        if (streamSenders.Any(sender => sender.Status is "live" or "starting"))
        {
            failureStatus = string.Empty;
            return false;
        }
        var detail = streamSenders
            .Where(static sender => sender.Status is "failed" or "warning")
            .Select(BuildOutputSenderFailureDetail)
            .FirstOrDefault(static item => !string.IsNullOrWhiteSpace(item));

        detail ??= snapshot.OutputHealth
            .Where(item =>
                item.Status is "failed" or "warning" &&
                OutputDestinationKind.IsStream(item.Destination))
            .Select(item => item.Message)
            .FirstOrDefault(static item => !string.IsNullOrWhiteSpace(item));

        // A session warning that is really an NDI sender's own warning is NDI's, not the stream's.
        var ndiTexts = snapshot.OutputSenderSession.Senders
            .Where(static sender => !OutputDestinationKind.IsStream(sender.Destination))
            .SelectMany(static sender => new[] { sender.Warning, sender.LastError })
            .Where(static text => !string.IsNullOrWhiteSpace(text))
            .ToList();
        detail ??= snapshot.OutputSenderSession.Warnings
            .FirstOrDefault(item => !string.IsNullOrWhiteSpace(item) && !ndiTexts.Contains(item));

        if (string.IsNullOrWhiteSpace(detail))
        {
            failureStatus = string.Empty;
            return false;
        }

        failureStatus = FormatStreamingFailureStatus("start", new InvalidOperationException(detail));
        return true;
    }

    /// <summary>
    /// True when a streaming-start failure means "not yet", not "no".
    ///
    /// A stream start races Program's first COMPOSED pixels: the senders are fed
    /// from the program tap, which is not producing the instant the destination is
    /// armed. Reporting that as a failure on the first poll is what made a healthy
    /// configuration read as "the encoder will not start" (owner, 2026-09-12 - two
    /// of the attempts that day were this, and the third succeeded unchanged).
    ///
    /// Deliberately narrow: ONLY the program-pixel readiness case. A refusal, a
    /// missing runtime or an incomplete configuration is answered immediately,
    /// because waiting on those only delays an honest answer.
    /// </summary>
    public static bool IsStreamingStartStillWarming(string? failureStatus)
    {
        if (string.IsNullOrWhiteSpace(failureStatus))
        {
            return false;
        }

        var lowered = failureStatus.ToLowerInvariant();
        // An explicit refusal outranks readiness: a destination that refused us is
        // not warming, even if the sender also had no pixels to offer it.
        if (lowered.Contains("refused the connection", StringComparison.Ordinal) ||
            lowered.Contains("error opening output", StringComparison.Ordinal) ||
            lowered.Contains("i/o error", StringComparison.Ordinal))
        {
            return false;
        }

        return lowered.Contains("frame-pixels-missing", StringComparison.Ordinal) ||
               lowered.Contains("waiting-for-frame", StringComparison.Ordinal) ||
               (lowered.Contains("waiting for", StringComparison.Ordinal) &&
                (lowered.Contains("program frame", StringComparison.Ordinal) ||
                 lowered.Contains("program pixels", StringComparison.Ordinal)));
    }

    private static string BuildOutputSenderFailureDetail(NativeMediaCoreOutputSender sender) =>
        string.Join(
            " ",
            new[] { sender.LastResultCode, sender.Warning, sender.RuntimeDetail, sender.LastError }
                .Where(static part => !string.IsNullOrWhiteSpace(part)));

    public static string FormatRecordingFailureStatus(string action, Exception exception)
    {
        var detail = NormalizeStreamingFailureDetail(exception.Message);
        var lowered = detail.ToLowerInvariant();
        var mediaCoreFailure =
            lowered.Contains("media core", StringComparison.Ordinal) ||
            lowered.Contains("media-core", StringComparison.Ordinal) ||
            lowered.Contains("native media core", StringComparison.Ordinal) ||
            lowered.Contains("native-media-core", StringComparison.Ordinal) ||
            lowered.Contains("json-rpc", StringComparison.Ordinal) ||
            lowered.Contains("json rpc", StringComparison.Ordinal) ||
            lowered.Contains("broken pipe", StringComparison.Ordinal) ||
            lowered.Contains("process exited", StringComparison.Ordinal) ||
            lowered.Contains("process is not running", StringComparison.Ordinal);
        var prefix = lowered.Contains("still applying another output change", StringComparison.Ordinal) ||
                     lowered.Contains("try again", StringComparison.Ordinal) && lowered.Contains("media core", StringComparison.Ordinal)
            ? "Media core is busy applying changes. Wait a moment and try Record again."
            : lowered.Contains("program frame", StringComparison.Ordinal) ||
              lowered.Contains("program pixels", StringComparison.Ordinal)
                ? "Program video is not ready. Put a valid source on Program before recording."
            : lowered.Contains("target folder", StringComparison.Ordinal) ||
              lowered.Contains("path", StringComparison.Ordinal) ||
              lowered.Contains("directory", StringComparison.Ordinal) ||
              lowered.Contains("disk", StringComparison.Ordinal)
                ? "Recording target is not ready. Check the folder path and disk space."
            : mediaCoreFailure
                ? "Media core failed while starting recording. Open Details for the native error."
                : "Media core rejected the recording request.";

        var normalizedAction = string.IsNullOrWhiteSpace(action) ? "request" : action.Trim();
        return $"Recording {normalizedAction} failed: {prefix} {detail}";
    }

    public static string FormatStreamingFailureStatus(string action, Exception exception)
    {
        var rawLowered = exception.Message?.ToLowerInvariant() ?? string.Empty;
        var detail = NormalizeStreamingFailureDetail(exception.Message);
        var lowered = detail.ToLowerInvariant();
        var rtmpContext =
            rawLowered.Contains("rtmp", StringComparison.Ordinal) ||
            rawLowered.Contains("rtmps", StringComparison.Ordinal) ||
            lowered.Contains("rtmp", StringComparison.Ordinal) ||
            lowered.Contains("rtmps", StringComparison.Ordinal);
        var ffmpegRuntimeMissing =
            lowered.Contains("ffmpeg executable", StringComparison.Ordinal) ||
            lowered.Contains("ffmpeg.exe was not found", StringComparison.Ordinal) ||
            lowered.Contains("ffmpeg folder not found", StringComparison.Ordinal) ||
            lowered.Contains("does not contain ffmpeg.exe", StringComparison.Ordinal) ||
            lowered.Contains("choose the bin folder", StringComparison.Ordinal);
        var mediaCoreFailure =
            lowered.Contains("media core", StringComparison.Ordinal) ||
            lowered.Contains("media-core", StringComparison.Ordinal) ||
            lowered.Contains("native media core", StringComparison.Ordinal) ||
            lowered.Contains("native-media-core", StringComparison.Ordinal) ||
            lowered.Contains("json-rpc", StringComparison.Ordinal) ||
            lowered.Contains("json rpc", StringComparison.Ordinal) ||
            lowered.Contains("broken pipe", StringComparison.Ordinal) ||
            lowered.Contains("process exited", StringComparison.Ordinal) ||
            lowered.Contains("process is not running", StringComparison.Ordinal);
        // A CODEC refusal (2026-09-20, StreamStartAdmission in the core): `prefix`
        // below is DERIVED from `detail` for this case (the core's own sentence,
        // stripped of the sender's "RTMP output failed." wrapper) rather than a
        // hand-written sentence distinct from it. Appending the raw `detail` after
        // it, as every other arm does, would print the same sentence twice. This
        // flag lets the final `return` below skip that append for this arm only.
        var isCodecRefusal =
            lowered.Contains("needs enhanced rtmp", StringComparison.Ordinal) ||
            lowered.Contains("needs a hardware encoder", StringComparison.Ordinal) ||
            lowered.Contains("hardware encoder failed to start", StringComparison.Ordinal) ||
            // 2026-09-20: the encoder starts and runs, but the stream it makes is
            // not deliverable (AV1's near-empty access units). Same arm as its
            // siblings so the core's named reason reaches the operator verbatim.
            lowered.Contains("does not produce a usable stream", StringComparison.Ordinal);
        var prefix = lowered.Contains("still applying another output change", StringComparison.Ordinal) ||
                     lowered.Contains("try again", StringComparison.Ordinal) && lowered.Contains("media core", StringComparison.Ordinal)
            ? "Media core is busy applying changes. Wait a moment and try Stream again."
            // A CODEC refusal (2026-09-20, StreamStartAdmission in the core): the
            // core's own sentence already names the codec and the fix; pass it
            // through untouched and never fall into the generic key/URL advice.
            // Checked BEFORE the destination-refused arm below so a codec refusal
            // is never mistaken for a connection problem.
            : isCodecRefusal
            ? StripRtmpOutputFailedPrefix(detail)
            // The DESTINATION refused us. Checked BEFORE the Program-pixels and
            // generic-RTMP branches because FFmpeg's own words ("Error opening
            // output ... I/O error") are the only evidence that separates "the
            // far end would not take the connection" from "your credentials are
            // wrong" - and leading with the stream key cost the owner two
            // minutes re-entering a key that was correct (2026-09-12).
            : lowered.Contains("error opening output", StringComparison.Ordinal) ||
              lowered.Contains("i/o error", StringComparison.Ordinal) ||
              lowered.Contains("connection refused", StringComparison.Ordinal)
            ? lowered.Contains("hls", StringComparison.Ordinal)
                ? "The HLS origin refused an HTTP PUT. Check that the playlist and segment paths accept uploads."
                : "The streaming destination refused the connection. Check the destination is live and accepting (a YouTube/Twitch stream has to be started there first), then the stream key and network."
            // "program frame" ALONE is NOT this case: it also matches "FFmpeg
            // process exited before accepting program frames", which sent every
            // FFmpeg exit to "put a valid source on Program". The sender is only
            // reporting readiness when it says it is WAITING ("waiting for a
            // program frame" / "waiting for composed BGRA program pixels") - an
            // exit is reporting a death.
            : lowered.Contains("waiting for", StringComparison.Ordinal) &&
              (lowered.Contains("program frame", StringComparison.Ordinal) ||
               lowered.Contains("program pixels", StringComparison.Ordinal))
            ? "Program video is not ready. Put a valid source on Program before streaming."
            : lowered.Contains("did not arm a native output sender", StringComparison.Ordinal) ||
              lowered.Contains("sender state idle", StringComparison.Ordinal)
                ? "Native output sender did not start. Check Stream settings and open Health for sender diagnostics."
            : lowered.Contains("select at least one stream destination", StringComparison.Ordinal)
                ? "No stream destination is selected. Enable RTMP, SRT, or HLS before streaming."
            : lowered.Contains("configure rtmp", StringComparison.Ordinal) ||
              lowered.Contains("rtmp server url", StringComparison.Ordinal) ||
              lowered.Contains("rtmp stream key", StringComparison.Ordinal)
                ? "RTMP settings are incomplete. Configure the server URL and stream key before streaming."
            : lowered.Contains("ndi", StringComparison.Ordinal) &&
              (lowered.Contains("output-unavailable", StringComparison.Ordinal) ||
               lowered.Contains("no ndi sender module", StringComparison.Ordinal) ||
               lowered.Contains("not available in this build", StringComparison.Ordinal) ||
               lowered.Contains("libndi runtime", StringComparison.Ordinal) ||
               lowered.Contains("needs the ndi runtime", StringComparison.Ordinal) ||
               lowered.Contains("runtime-missing", StringComparison.Ordinal) ||
               lowered.Contains("missing ndi-output", StringComparison.Ordinal))
                ? "NDI output is not available. Install NDI Tools or the NDI Runtime from ndi.video, or use a build with NDI output enabled."
            : lowered.Contains("srt", StringComparison.Ordinal) &&
              (lowered.Contains("configure", StringComparison.Ordinal) ||
               lowered.Contains("must", StringComparison.Ordinal) ||
               lowered.Contains("passphrase", StringComparison.Ordinal))
                ? "SRT settings are incomplete. Check host, port, latency, and passphrase before streaming."
            : lowered.Contains("srt", StringComparison.Ordinal) &&
              (lowered.Contains("output-unavailable", StringComparison.Ordinal) ||
               lowered.Contains("no srt sender module", StringComparison.Ordinal) ||
               lowered.Contains("not available in this build", StringComparison.Ordinal) ||
               lowered.Contains("missing srt-output", StringComparison.Ordinal))
                ? "SRT output is not available in this build. Use RTMP/NDI or install a build with SRT output enabled."
            : lowered.Contains("hls", StringComparison.Ordinal) &&
              (lowered.Contains("playlist url", StringComparison.Ordinal) ||
               lowered.Contains("requires h.264", StringComparison.Ordinal))
                ? "HLS settings are incomplete. Enter an HTTP PUT playlist URL and choose H.264."
            : lowered.Contains("hls", StringComparison.Ordinal) &&
              (lowered.Contains("output-unavailable", StringComparison.Ordinal) ||
               lowered.Contains("missing hls-output", StringComparison.Ordinal))
                ? "HLS output is not available in this native core build."
            : lowered.Contains("ffmpeg", StringComparison.Ordinal) && ffmpegRuntimeMissing
                ? "FFmpeg is not ready. Choose the FFmpeg bin folder in Settings > FFmpeg."
                : rtmpContext ||
                  lowered.Contains("connection refused", StringComparison.Ordinal)
                    ? "RTMP output failed. Check the server URL, stream key, and network."
                    : mediaCoreFailure
                        ? "Media core failed while starting stream. Open Details for the native error."
                        : "Media core rejected the stream request.";

        var normalizedAction = string.IsNullOrWhiteSpace(action) ? "request" : action.Trim();
        // The codec-refusal arm's `prefix` IS the (stripped) `detail` - appending
        // `detail` again would print the core's sentence twice. Every other arm's
        // `prefix` is a hand-written sentence distinct from the raw `detail`, so
        // appending it there is a genuine second, complementary piece of evidence.
        return isCodecRefusal
            ? $"Streaming {normalizedAction} failed: {prefix}"
            : $"Streaming {normalizedAction} failed: {prefix} {detail}";
    }

    public static string FormatOutputStatusBrief(string? status)
    {
        if (string.IsNullOrWhiteSpace(status))
        {
            return "Outputs idle";
        }

        var normalized = status.Trim();
        if (normalized.StartsWith("Streaming start failed:", StringComparison.OrdinalIgnoreCase))
        {
            return FormatStreamingFailureBrief(normalized, "Streaming start failed");
        }

        if (normalized.StartsWith("Streaming stop failed:", StringComparison.OrdinalIgnoreCase))
        {
            return "Stream stop failed";
        }

        if (normalized.StartsWith("Recording start failed:", StringComparison.OrdinalIgnoreCase))
        {
            return FormatRecordingFailureBrief(normalized, "Recording start failed");
        }

        if (normalized.StartsWith("Recording stop failed:", StringComparison.OrdinalIgnoreCase))
        {
            return "Recording stop failed";
        }

        if (normalized.StartsWith("Streaming settings sync failed:", StringComparison.OrdinalIgnoreCase))
        {
            return "Stream settings failed";
        }

        if (normalized.StartsWith("Streaming settings failed:", StringComparison.OrdinalIgnoreCase))
        {
            return FormatStreamingFailureBrief(normalized, "Stream settings failed");
        }

        if (normalized.StartsWith("RTMP output failed:", StringComparison.OrdinalIgnoreCase) ||
            normalized.StartsWith("RTMPS output failed:", StringComparison.OrdinalIgnoreCase) ||
            normalized.StartsWith("SRT output failed:", StringComparison.OrdinalIgnoreCase) ||
            normalized.StartsWith("NDI output failed:", StringComparison.OrdinalIgnoreCase))
        {
            var separatorIndex = normalized.IndexOf(':', StringComparison.Ordinal);
            return separatorIndex > 0 ? normalized[..separatorIndex] : "Streaming failed";
        }

        if (normalized.StartsWith("Output warning:", StringComparison.OrdinalIgnoreCase) ||
            normalized.StartsWith("Output failed:", StringComparison.OrdinalIgnoreCase))
        {
            if (normalized.Contains("rtmp", StringComparison.OrdinalIgnoreCase) ||
                normalized.Contains("rtmps", StringComparison.OrdinalIgnoreCase) ||
                normalized.Contains("ffmpeg", StringComparison.OrdinalIgnoreCase))
            {
                return normalized.Contains("failed", StringComparison.OrdinalIgnoreCase)
                    ? "RTMP output failed"
                    : "RTMP output warning";
            }

            return normalized.Contains("failed", StringComparison.OrdinalIgnoreCase)
                ? "Output failed"
                : "Output warning";
        }

        if (normalized.StartsWith("RTMP output warning:", StringComparison.OrdinalIgnoreCase) ||
            normalized.StartsWith("RTMPS output warning:", StringComparison.OrdinalIgnoreCase) ||
            normalized.StartsWith("SRT output warning:", StringComparison.OrdinalIgnoreCase) ||
            normalized.StartsWith("NDI output warning:", StringComparison.OrdinalIgnoreCase))
        {
            return "Stream warning";
        }

        if (normalized.Contains("failed", StringComparison.OrdinalIgnoreCase) ||
            normalized.Contains("error", StringComparison.OrdinalIgnoreCase))
        {
            return "Output failed";
        }

        return normalized.Length <= 28 ? normalized : $"{normalized[..25]}...";
    }

    private static string FormatRecordingFailureBrief(string normalized, string fallback)
    {
        if (normalized.Contains("Program video is not ready", StringComparison.OrdinalIgnoreCase))
        {
            return "Program video not ready";
        }

        if (normalized.Contains("Recording target is not ready", StringComparison.OrdinalIgnoreCase))
        {
            return "Recording target not ready";
        }

        if (normalized.Contains("Media core rejected", StringComparison.OrdinalIgnoreCase))
        {
            return "Media core rejected recording";
        }

        if (normalized.Contains("Media core failed", StringComparison.OrdinalIgnoreCase))
        {
            if (normalized.Contains("process exited", StringComparison.OrdinalIgnoreCase) ||
                normalized.Contains("process is not running", StringComparison.OrdinalIgnoreCase))
            {
                return "Native core exited";
            }

            if (normalized.Contains("broken pipe", StringComparison.OrdinalIgnoreCase))
            {
                return "Native core pipe failed";
            }

            return "Media core failed";
        }

        if (normalized.Contains("Media core is busy", StringComparison.OrdinalIgnoreCase))
        {
            return "Media core busy";
        }

        return fallback;
    }

    private static string FormatStreamingFailureBrief(string normalized, string fallback)
    {
        if (normalized.Contains("Program video is not ready", StringComparison.OrdinalIgnoreCase))
        {
            return "Program video not ready";
        }

        if (normalized.Contains("Native output sender did not start", StringComparison.OrdinalIgnoreCase))
        {
            return "Stream sender not armed";
        }

        // The far end would not take the connection. Distinct from "RTMP output
        // failed" so the compact readout does not point an operator at settings
        // that are already correct.
        if (normalized.Contains("destination refused the connection", StringComparison.OrdinalIgnoreCase))
        {
            return "Destination refused";
        }

        // A codec refusal (2026-09-20, StreamStartAdmission) - same substrings as
        // the full-sentence ladder arm above, so the compact chip never disagrees
        // with the detailed status about what kind of failure this is.
        if (normalized.Contains("needs enhanced rtmp", StringComparison.OrdinalIgnoreCase) ||
            normalized.Contains("needs a hardware encoder", StringComparison.OrdinalIgnoreCase) ||
            normalized.Contains("hardware encoder failed to start", StringComparison.OrdinalIgnoreCase) ||
            normalized.Contains("does not produce a usable stream", StringComparison.OrdinalIgnoreCase))
        {
            return "Codec refused";
        }

        if (normalized.Contains("RTMP output failed", StringComparison.OrdinalIgnoreCase))
        {
            return "RTMP output failed";
        }

        if (normalized.Contains("No stream destination is selected", StringComparison.OrdinalIgnoreCase))
        {
            return "No stream destination";
        }

        if (normalized.Contains("RTMP settings are incomplete", StringComparison.OrdinalIgnoreCase))
        {
            return "RTMP settings missing";
        }

        if (normalized.Contains("NDI output is not available", StringComparison.OrdinalIgnoreCase))
        {
            return "NDI unavailable";
        }

        if (normalized.Contains("SRT settings are incomplete", StringComparison.OrdinalIgnoreCase))
        {
            return "SRT settings missing";
        }

        if (normalized.Contains("SRT output is not available", StringComparison.OrdinalIgnoreCase))
        {
            return "SRT unavailable";
        }

        if (normalized.Contains("FFmpeg is not ready", StringComparison.OrdinalIgnoreCase))
        {
            return "FFmpeg not ready";
        }

        if (normalized.Contains("Media core rejected", StringComparison.OrdinalIgnoreCase))
        {
            return "Media core rejected stream";
        }

        if (normalized.Contains("Media core failed", StringComparison.OrdinalIgnoreCase))
        {
            if (normalized.Contains("process exited", StringComparison.OrdinalIgnoreCase) ||
                normalized.Contains("process is not running", StringComparison.OrdinalIgnoreCase))
            {
                return "Native core exited";
            }

            if (normalized.Contains("broken pipe", StringComparison.OrdinalIgnoreCase))
            {
                return "Native core pipe failed";
            }

            return "Media core failed";
        }

        if (normalized.Contains("Media core is busy", StringComparison.OrdinalIgnoreCase))
        {
            return "Media core busy";
        }

        return fallback;
    }

    public static bool ShouldShowOutputStatusDetails(string? status)
    {
        if (string.IsNullOrWhiteSpace(status))
        {
            return false;
        }

        var normalized = status.Trim();
        return normalized.Length > 28 ||
            normalized.Contains("failed", StringComparison.OrdinalIgnoreCase) ||
            normalized.Contains("error", StringComparison.OrdinalIgnoreCase) ||
            normalized.Contains("rejected", StringComparison.OrdinalIgnoreCase);
    }

    // The core's codec-refusal sentences arrive prefixed "RTMP output failed. "
    // by the sender (NormalizeStreamingFailureDetail's noisy-prefix list does not
    // strip it - that list targets internal wire wrappers, not this sender's own
    // prefix), so this strips just that one prefix without touching anything
    // NormalizeStreamingFailureDetail already handled.
    private static string StripRtmpOutputFailedPrefix(string detail)
    {
        const string prefix = "RTMP output failed.";
        var trimmed = detail.Trim();
        return trimmed.StartsWith(prefix, StringComparison.OrdinalIgnoreCase)
            ? trimmed[prefix.Length..].Trim()
            : trimmed;
    }

    internal static string NormalizeStreamingFailureDetail(string? message)
    {
        var detail = string.IsNullOrWhiteSpace(message)
            ? "No native error detail was returned."
            : message.Trim();

        if (detail.Contains("media-core sync in flight", StringComparison.OrdinalIgnoreCase) ||
            detail.Contains("sync in flight", StringComparison.OrdinalIgnoreCase) &&
            detail.Contains("backpressure", StringComparison.OrdinalIgnoreCase))
        {
            return "Media core is still applying another output change. Wait a moment and try again.";
        }

        string[] noisyPrefixes =
        [
            "media-core sync failed:",
            "native-media-core-sync failed:",
            "native media core sync failed:",
            "media-core request failed:",
            "native media core request failed:",
            "start-program-output failed:",
            "start-program-output failed.",
            "program-output failed:",
            "program-output failed.",
            "stop-program-output failed:",
            "stop-program-output failed.",
            "output sender failed during sync:",
            "output sender failed:",
            "rtmp output sender failed:",
            "rtmp sender failed:"
        ];

        var changed = true;
        while (changed)
        {
            changed = false;
            foreach (var prefix in noisyPrefixes)
            {
                if (!detail.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
                {
                    continue;
                }

                detail = detail[prefix.Length..].Trim();
                changed = true;
            }
        }

        if (detail.Equals("missing:ffmpeg executable", StringComparison.OrdinalIgnoreCase))
        {
            return "FFmpeg executable was not found in the configured bin folder, app folder, or PATH.";
        }

        return detail;
    }

    public static string? ValidateStreamDestinationCapabilities(
        bool streamRtmpEnabled,
        bool streamSrtEnabled,
        NativeMediaCoreProfile? profile,
        bool hlsEnabled = false)
    {
        if (profile is null)
        {
            return null;
        }

        if (streamRtmpEnabled && !HasNativeOutputCapability(profile, "rtmp-output"))
        {
            return "RTMP output is selected, but the native media core profile is missing rtmp-output.";
        }

        if (streamSrtEnabled && !HasNativeOutputCapability(profile, "srt-output"))
        {
            return "SRT output is selected, but the native media core profile is missing srt-output.";
        }

        if (hlsEnabled && !HasNativeOutputCapability(profile, "hls-output"))
        {
            return "HLS output is selected, but the native media core profile is missing hls-output.";
        }

        return null;
    }

    internal static bool HasNativeOutputCapability(NativeMediaCoreProfile profile, string capability) =>
        profile.HasAvailableCapability(capability);

    /// <summary>
    /// #1612: the canvas Program is RUNNING at, from the frame the core composed (not the saved setting): "3840x2160 · 60 fps",
    /// or "Not running" before the core has composed a frame. Settings shows this under the canvas picker, so it never presents a
    /// canvas size that is not running. A canvas change applies live, so the two agree within a frame or two.
    /// </summary>
    public static string RunningCanvasSummary(NativeMediaCoreStateSnapshot? snapshot)
    {
        if (RunningCanvasSize(snapshot) is not { } size) return "Not running";
        var fps = snapshot!.ProgramFrame?.Fps is > 0 and var frameFps ? frameFps : snapshot.OutputProfile.Fps;
        return fps > 0
            ? string.Create(System.Globalization.CultureInfo.InvariantCulture, $"Running · {size.Width}x{size.Height} · {fps} fps")
            : string.Create(System.Globalization.CultureInfo.InvariantCulture, $"Running · {size.Width}x{size.Height}");
    }

    /// <summary>The size of the last frame Program composed, or null before the first one.</summary>
    public static (int Width, int Height)? RunningCanvasSize(NativeMediaCoreStateSnapshot? snapshot) =>
        snapshot?.ProgramFrame is { Width: > 0, Height: > 0 } frame ? (frame.Width, frame.Height) : null;

    public static string ResolveProgramResolutionLabel(NativeMediaCoreStateSnapshot snapshot)
    {
        // #1612: the footer's PROGRAM value is the size Program actually composed.
        if (RunningCanvasSize(snapshot) is { } running)
        {
            return TransportFormatting.ShortResolutionLabel($"{running.Width}x{running.Height}", snapshot.OutputProfile.Fps);
        }
        var profile = snapshot.OutputProfile;
        if (profile.Width > 0 && profile.Height > 0)
        {
            return TransportFormatting.ShortResolutionLabel($"{profile.Width}x{profile.Height}", profile.Fps);
        }

        return TransportFormatting.ShortResolutionLabel(profile.Resolution, profile.Fps);
    }
}
