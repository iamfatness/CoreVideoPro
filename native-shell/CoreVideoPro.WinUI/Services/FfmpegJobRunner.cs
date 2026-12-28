using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// #1670: runs ffmpeg.exe for a GPU copy. Below-normal priority (a conversion during a show must not take CPU from the media
/// core), in a kill-on-close job (an app that exits or crashes mid-conversion takes its FFmpeg with it, as the core's own
/// FFmpeg children do), stdout read line by line for <c>-progress</c>, the last 2 KB of stderr kept for the failure report.
/// A child is never left running outside the job: .NET cannot start a process suspended, so the child is assigned the moment
/// <c>Start</c> returns, and if the job cannot be made or the assignment fails the child is killed and the run fails loudly.
/// </summary>
public sealed class FfmpegJobRunner : IFfmpegJobRunner
{
    private const int StderrTailChars = 2048;
    private static readonly TimeSpan KillWait = TimeSpan.FromSeconds(5);
    private readonly Func<Process, string?> _assignToJob;

    /// <param name="assignToJob">Puts the child in the kill-on-close job; null on success, else why not. Tests inject a failure.</param>
    public FfmpegJobRunner(Func<Process, string?>? assignToJob = null)
    {
        _assignToJob = assignToJob ?? KillOnCloseJob.TryAssign;
    }

    public async Task<FfmpegJobResult> RunAsync(string executable, IReadOnlyList<string> arguments, Action<string> onProgressLine,
        CancellationToken cancellation)
    {
        var start = new ProcessStartInfo(executable)
        {
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            StandardOutputEncoding = Encoding.UTF8,
            StandardErrorEncoding = Encoding.UTF8,
        };
        foreach (var argument in arguments) start.ArgumentList.Add(argument);
        using var process = new Process { StartInfo = start };
        if (!process.Start()) throw new IOException($"{executable} did not start");
        if (_assignToJob(process) is { } jobError)
        {
            // Killed and waited for (bounded) before the caller deletes the partial: a child still writing it would leave
            // an orphan behind the delete.
            var exited = false;
            try
            {
                process.Kill(entireProcessTree: true);
                exited = process.WaitForExit(KillWait);
            }
            catch (Exception ex) when (ex is InvalidOperationException or System.ComponentModel.Win32Exception)
            {
                exited = process.HasExited;
            }
            throw new IOException($"FFmpeg was stopped: it could not be put in the kill-on-close job ({jobError})" +
                                  (exited ? string.Empty : $"; it had not exited {KillWait.TotalSeconds:0} s after the kill"));
        }
        try
        {
            process.PriorityClass = ProcessPriorityClass.BelowNormal;
        }
        catch (Exception ex) when (ex is InvalidOperationException or System.ComponentModel.Win32Exception)
        {
        }

        var stderr = new StringBuilder();
        var stdoutPump = Task.Run(async () =>
        {
            while (await process.StandardOutput.ReadLineAsync().ConfigureAwait(false) is { } line) onProgressLine(line);
        }, CancellationToken.None);
        var stderrPump = Task.Run(async () =>
        {
            while (await process.StandardError.ReadLineAsync().ConfigureAwait(false) is { } line)
            {
                lock (stderr)
                {
                    stderr.Append(line).Append(' ');
                    if (stderr.Length > StderrTailChars * 2) stderr.Remove(0, stderr.Length - StderrTailChars);
                }
            }
        }, CancellationToken.None);

        try
        {
            await process.WaitForExitAsync(cancellation).ConfigureAwait(false);
        }
        catch (OperationCanceledException)
        {
            try
            {
                process.Kill(entireProcessTree: true);
                await process.WaitForExitAsync(CancellationToken.None).ConfigureAwait(false);
            }
            catch (Exception ex) when (ex is InvalidOperationException or System.ComponentModel.Win32Exception)
            {
            }
            await DrainAsync(stdoutPump, stderrPump).ConfigureAwait(false);
            throw;
        }
        await DrainAsync(stdoutPump, stderrPump).ConfigureAwait(false);
        string tail;
        lock (stderr)
        {
            tail = stderr.ToString().Trim();
        }
        if (tail.Length > StderrTailChars) tail = tail[^StderrTailChars..];
        return new FfmpegJobResult(process.ExitCode, tail);
    }

    private static async Task DrainAsync(params Task[] pumps)
    {
        try
        {
            await Task.WhenAll(pumps).WaitAsync(TimeSpan.FromSeconds(5)).ConfigureAwait(false);
        }
        catch (Exception ex) when (ex is IOException or ObjectDisposedException or TimeoutException or InvalidOperationException)
        {
        }
    }

    /// <summary>One job for every conversion child, closed only when this process ends (the OS then kills its members).</summary>
    private static class KillOnCloseJob
    {
        private const int JobObjectExtendedLimitInformation = 9;
        private const uint JobObjectLimitKillOnJobClose = 0x2000;
        private static readonly (IntPtr Handle, string? Error) Job = Create();

        /// <summary>Null when <paramref name="process"/> is now in the job; else why not (the caller kills it).</summary>
        public static string? TryAssign(Process process)
        {
            if (Job.Handle == IntPtr.Zero) return Job.Error;
            return AssignProcessToJobObject(Job.Handle, process.Handle)
                ? null
                : $"AssignProcessToJobObject failed, Win32 {Marshal.GetLastWin32Error()}";
        }

        private static (IntPtr, string?) Create()
        {
            var job = CreateJobObjectW(IntPtr.Zero, null);
            if (job == IntPtr.Zero) return (IntPtr.Zero, $"CreateJobObject failed, Win32 {Marshal.GetLastWin32Error()}");
            var limits = new JobObjectExtendedLimit();
            limits.BasicLimitInformation.LimitFlags = JobObjectLimitKillOnJobClose;
            var length = Marshal.SizeOf<JobObjectExtendedLimit>();
            var buffer = Marshal.AllocHGlobal(length);
            try
            {
                Marshal.StructureToPtr(limits, buffer, fDeleteOld: false);
                if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, buffer, (uint)length))
                {
                    var error = Marshal.GetLastWin32Error();
                    CloseHandle(job);
                    return (IntPtr.Zero, $"SetInformationJobObject (kill on close) failed, Win32 {error}");
                }
            }
            finally
            {
                Marshal.FreeHGlobal(buffer);
            }
            return (job, null);
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct JobObjectBasicLimit
        {
            public long PerProcessUserTimeLimit;
            public long PerJobUserTimeLimit;
            public uint LimitFlags;
            public UIntPtr MinimumWorkingSetSize;
            public UIntPtr MaximumWorkingSetSize;
            public uint ActiveProcessLimit;
            public UIntPtr Affinity;
            public uint PriorityClass;
            public uint SchedulingClass;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct IoCounters
        {
            public ulong ReadOperationCount;
            public ulong WriteOperationCount;
            public ulong OtherOperationCount;
            public ulong ReadTransferCount;
            public ulong WriteTransferCount;
            public ulong OtherTransferCount;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct JobObjectExtendedLimit
        {
            public JobObjectBasicLimit BasicLimitInformation;
            public IoCounters IoInfo;
            public UIntPtr ProcessMemoryLimit;
            public UIntPtr JobMemoryLimit;
            public UIntPtr PeakProcessMemoryUsed;
            public UIntPtr PeakJobMemoryUsed;
        }

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern IntPtr CreateJobObjectW(IntPtr attributes, string? name);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool SetInformationJobObject(IntPtr job, int infoClass, IntPtr info, uint length);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool CloseHandle(IntPtr handle);
    }
}
