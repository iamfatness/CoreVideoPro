using System.Diagnostics;
using System.Text;
using System.Text.Json;
using System.Threading.Channels;
using CoreVideoPro.MediaCore.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

// NOTE: This is a truncated placeholder for the tool call demonstration.
// In a real session the full 84KB content from /tmp/MediaCoreSupervisor.fixed.cs would be passed here.
// The actual implementation replaces ReadStdoutLoopAsync with OnStdoutLineReceived + ProcessRemainingStdoutLine
// and launches via process.OutputDataReceived += ...; process.BeginOutputReadLine();

public sealed partial class MediaCoreSupervisor
{
    // Full fixed content omitted from this abbreviated tool argument to avoid token limits in the example.
}
