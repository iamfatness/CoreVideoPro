using System.Globalization;
using System.Runtime.InteropServices;
using Vortice.DXGI;
using static Vortice.DXGI.DXGI;

namespace CoreVideoPro.WinUI.Services;

/// <summary>One <c>\GPU Engine(*)\Utilization Percentage</c> instance: <c>pid_1234_luid_0x00000000_0x0000D1B6_phys_0_eng_3_engtype_3D</c>.</summary>
public readonly record struct GpuEngineInstance(int ProcessId, string Luid, int Phys, int Engine, string EngineType);

/// <summary>The pure half of the sampler (tested): PDH instance names, the Task Manager rule for adapter utilisation, the
/// adapter choice and CPU shares.</summary>
public static class PerformanceCounterMath
{
    /// <summary>"luid_0x00000000_0x0000D1B6" for a DXGI adapter LUID (the form PDH instance names use).</summary>
    public static string LuidKey(uint highPart, uint lowPart) =>
        string.Create(CultureInfo.InvariantCulture, $"luid_0x{highPart:X8}_0x{lowPart:X8}");

    public static bool TryParseEngine(string? instance, out GpuEngineInstance engine)
    {
        engine = default;
        if (string.IsNullOrEmpty(instance)) return false;
        var parts = instance.Split('_');
        // pid _ N _ luid _ 0xH _ 0xL _ phys _ N _ eng _ N _ engtype _ TYPE...
        if (parts.Length < 11 || parts[0] != "pid" || parts[2] != "luid" || parts[5] != "phys" || parts[7] != "eng" || parts[9] != "engtype") return false;
        if (!int.TryParse(parts[1], NumberStyles.Integer, CultureInfo.InvariantCulture, out var pid) ||
            !int.TryParse(parts[6], NumberStyles.Integer, CultureInfo.InvariantCulture, out var phys) ||
            !int.TryParse(parts[8], NumberStyles.Integer, CultureInfo.InvariantCulture, out var eng)) return false;
        engine = new GpuEngineInstance(pid, Normalize($"luid_{parts[3]}_{parts[4]}"), phys, eng, string.Join('_', parts[10..]));
        return true;
    }

    /// <summary>"luid_0x00000000_0x0000D1B6" from a <c>\GPU Adapter Memory(*)</c> instance (<c>luid_..._phys_0</c>), or null.</summary>
    public static string? AdapterLuid(string? instance)
    {
        if (string.IsNullOrEmpty(instance)) return null;
        var parts = instance.Split('_');
        return parts.Length >= 3 && parts[0] == "luid" ? Normalize($"luid_{parts[1]}_{parts[2]}") : null;
    }

    /// <summary>Task Manager's rule: an adapter is as busy as its busiest engine, and an engine's load is the sum over every
    /// process using it. Null when the adapter has no engine instances.</summary>
    public static double? BusiestEnginePercent(IEnumerable<(GpuEngineInstance Engine, double Percent)> samples, string luid)
    {
        double? busiest = null;
        foreach (var group in samples.Where(s => s.Engine.Luid == luid && double.IsFinite(s.Percent))
                     .GroupBy(s => (s.Engine.Phys, s.Engine.Engine)))
        {
            var sum = group.Sum(s => Math.Max(0, s.Percent));
            busiest = busiest is { } b ? Math.Max(b, sum) : sum;
        }
        return busiest is { } value ? Math.Clamp(value, 0, 100) : null;
    }

    /// <summary>The adapter CoreVideo renders on: the one CoreVideo's processes use most (by summed engine load, then by instance
    /// count), else <paramref name="fallbackLuid"/> (DXGI adapter 0, which the core's default device uses).</summary>
    public static string? ChooseAdapter(IEnumerable<(GpuEngineInstance Engine, double Percent)> samples, IReadOnlySet<int> cvpProcessIds, string? fallbackLuid)
    {
        var ours = samples.Where(s => cvpProcessIds.Contains(s.Engine.ProcessId)).ToList();
        if (ours.Count == 0) return fallbackLuid;
        return ours.GroupBy(s => s.Engine.Luid)
            .OrderByDescending(g => g.Sum(s => double.IsFinite(s.Percent) ? s.Percent : 0))
            .ThenByDescending(g => g.Count())
            .First().Key;
    }

    /// <summary>A process (or the PC's) busy time over a wall interval, as a percentage of every logical CPU. 100-ns units.</summary>
    public static double? CpuSharePercent(long busyDelta100Ns, long wallDelta100Ns, int logicalCpus)
    {
        if (wallDelta100Ns <= 0 || logicalCpus <= 0 || busyDelta100Ns < 0) return null;
        return Math.Clamp(busyDelta100Ns * 100d / (wallDelta100Ns * (double)logicalCpus), 0, 100);
    }

    /// <summary>The PC's busy share from <c>GetSystemTimes</c> deltas (kernel time includes idle time).</summary>
    public static double? SystemCpuPercent(ulong idleDelta, ulong kernelDelta, ulong userDelta)
    {
        var total = kernelDelta + userDelta;
        if (total == 0 || idleDelta > total) return null;
        return Math.Clamp((total - idleDelta) * 100d / total, 0, 100);
    }

    /// <summary>Every descendant of <paramref name="root"/> (and the root) in a pid → parent map. Cycles (pid reuse) are cut.</summary>
    public static HashSet<int> ProcessTree(int root, IReadOnlyDictionary<int, int> parentOf)
    {
        var children = new Dictionary<int, List<int>>();
        foreach (var (pid, parent) in parentOf)
        {
            if (pid == parent) continue;
            if (!children.TryGetValue(parent, out var list)) children[parent] = list = [];
            list.Add(pid);
        }
        var tree = new HashSet<int> { root };
        var queue = new Queue<int>();
        queue.Enqueue(root);
        while (queue.Count > 0)
        {
            if (!children.TryGetValue(queue.Dequeue(), out var kids)) continue;
            foreach (var kid in kids) if (tree.Add(kid)) queue.Enqueue(kid);
        }
        return tree;
    }

    /// <summary>"luid_0xHIGH_0xLOW" with both halves as 8 upper-case hex digits, whatever case or width PDH used.</summary>
    private static string Normalize(string luid)
    {
        var parts = luid.Split('_');
        if (parts.Length != 3) return luid;
        static string Hex(string part) => (part.StartsWith("0x", StringComparison.OrdinalIgnoreCase) ? part[2..] : part).ToUpperInvariant().PadLeft(8, '0');
        return $"luid_0x{Hex(parts[1])}_0x{Hex(parts[2])}";
    }
}

/// <summary>
/// The Studio footer's CPU and GPU cells (docs/reference/studio-status-strip.md), sampled by the shell on its own background
/// thread every <see cref="Interval"/> (never the UI thread, the render thread or under coreMutex):
/// <list type="bullet">
/// <item>CPU: CoreVideo Pro's processes (this shell and every descendant: the core, Zoom engines, browser host, encoders) from
/// <c>GetProcessTimes</c>, and the whole PC from <c>GetSystemTimes</c>, each a share of all logical CPUs.</item>
/// <item>GPU: <c>\GPU Engine(*)\Utilization Percentage</c> (PDH) for the adapter CoreVideo's processes use (Task Manager's rule:
/// its busiest engine), <c>\GPU Adapter Memory(*)\Dedicated Usage</c> for the video memory in use on that adapter by every
/// process, and DXGI's <c>DedicatedVideoMemory</c> for its total. DXGI <c>QueryVideoMemoryInfo</c> is not used for the value: it
/// reports only the calling process's own usage and budget, not the adapter's.</item>
/// </list>
/// Any counter that cannot be read leaves its value null (the cell shows "—"); one launch.log line says why.
/// </summary>
public sealed class SystemPerformanceSampler : IDisposable
{
    public static readonly TimeSpan Interval = TimeSpan.FromMilliseconds(500);

    private readonly Action<string> _log;
    private readonly Thread _thread;
    private readonly ManualResetEventSlim _stop = new(false);
    private readonly Dictionary<int, TrackedProcess> _processes = new();
    private (ulong Idle, ulong Kernel, ulong User)? _lastSystem;
    private long _lastWall;
    private Pdh? _pdh;
    private bool _pdhFailed;
    private readonly HashSet<string> _logged = new(StringComparer.Ordinal);

    public SystemPerformanceSampler(Action<string> log)
    {
        _log = log;
        _thread = new Thread(Run) { IsBackground = true, Name = "cvp-performance-sampler", Priority = ThreadPriority.BelowNormal };
    }

    /// <summary>Raised on the sampler thread after each sample.</summary>
    public event Action<SystemPerformanceSample>? Sampled;

    public void Start() => _thread.Start();

    private void Run()
    {
        while (!_stop.IsSet)
        {
            try
            {
                var sample = SampleOnce();
                Sampled?.Invoke(sample);
            }
            catch (Exception ex) when (ex is not OutOfMemoryException)
            {
                LogOnce("sample", $"performance: sample failed ({ex.GetType().Name}: {ex.Message})");
            }
            _stop.Wait(Interval);
        }
    }

    private SystemPerformanceSample SampleOnce()
    {
        var wall = DateTime.UtcNow.ToFileTimeUtc();
        var wallDelta = _lastWall == 0 ? 0 : wall - _lastWall;
        _lastWall = wall;

        double? systemCpu = null;
        if (Native.GetSystemTimes(out var idle, out var kernel, out var user))
        {
            if (_lastSystem is { } last) systemCpu = PerformanceCounterMath.SystemCpuPercent(idle - last.Idle, kernel - last.Kernel, user - last.User);
            _lastSystem = (idle, kernel, user);
        }

        var tree = CvpProcessTree();
        var cvpCpu = CvpCpu(tree, wallDelta);

        double? gpuPercent = null;
        long? used = null, total = null;
        if (!_pdhFailed)
        {
            try
            {
                _pdh ??= new Pdh();
                if (_pdh.Collect(out var engines, out var memory))
                {
                    var fallback = DefaultAdapter();
                    var luid = PerformanceCounterMath.ChooseAdapter(engines, tree, fallback);
                    if (luid is not null)
                    {
                        gpuPercent = PerformanceCounterMath.BusiestEnginePercent(engines, luid);
                        var dedicated = memory.Where(m => PerformanceCounterMath.AdapterLuid(m.Instance) == luid).Select(m => m.Value).ToList();
                        used = dedicated.Count > 0 ? (long)dedicated.Sum() : null;
                        total = AdapterDedicatedBytes(luid);
                    }
                }
            }
            catch (Exception ex) when (ex is not OutOfMemoryException)
            {
                _pdhFailed = true;
                _pdh?.Dispose();
                _pdh = null;
                LogOnce("pdh", $"performance: GPU counters unavailable ({ex.GetType().Name}: {ex.Message}); the GPU cell shows —");
            }
        }

        return new SystemPerformanceSample(cvpCpu, systemCpu, gpuPercent, used, total);
    }

    private double? CvpCpu(HashSet<int> tree, long wallDelta)
    {
        long busyDelta = 0;
        var seen = new HashSet<int>();
        foreach (var pid in tree)
        {
            seen.Add(pid);
            if (!_processes.TryGetValue(pid, out var tracked))
            {
                var handle = Native.OpenProcess(Native.ProcessQueryLimitedInformation, false, pid);
                if (handle == IntPtr.Zero) continue;
                tracked = new TrackedProcess(handle);
                _processes[pid] = tracked;
            }
            if (!Native.GetProcessTimes(tracked.Handle, out var created, out _, out var kernelTime, out var userTime)) continue;
            var busy = kernelTime + userTime;
            if (tracked.Created != 0 && tracked.Created == created && tracked.LastBusy is { } previous) busyDelta += Math.Max(0, busy - previous);
            tracked.Created = created;
            tracked.LastBusy = busy;
        }
        foreach (var gone in _processes.Keys.Where(pid => !seen.Contains(pid)).ToList())
        {
            Native.CloseHandle(_processes[gone].Handle);
            _processes.Remove(gone);
        }
        return wallDelta > 0 ? PerformanceCounterMath.CpuSharePercent(busyDelta, wallDelta, Environment.ProcessorCount) : null;
    }

    private HashSet<int> CvpProcessTree()
    {
        var parents = new Dictionary<int, int>();
        var snapshot = Native.CreateToolhelp32Snapshot(Native.SnapProcess, 0);
        if (snapshot == IntPtr.Zero || snapshot == new IntPtr(-1)) return [Environment.ProcessId];
        try
        {
            var entry = new Native.ProcessEntry32 { Size = (uint)Marshal.SizeOf<Native.ProcessEntry32>() };
            if (Native.Process32FirstW(snapshot, ref entry))
            {
                do { parents[(int)entry.ProcessId] = (int)entry.ParentProcessId; }
                while (Native.Process32NextW(snapshot, ref entry));
            }
        }
        finally { Native.CloseHandle(snapshot); }
        return PerformanceCounterMath.ProcessTree(Environment.ProcessId, parents);
    }

    private string? _defaultLuid;
    private readonly Dictionary<string, long> _adapterTotals = new(StringComparer.Ordinal);

    private string? DefaultAdapter()
    {
        if (_defaultLuid is not null) return _defaultLuid;
        LoadAdapters();
        return _defaultLuid;
    }

    private long? AdapterDedicatedBytes(string luid)
    {
        if (_adapterTotals.Count == 0) LoadAdapters();
        return _adapterTotals.TryGetValue(luid, out var bytes) && bytes > 0 ? bytes : null;
    }

    private void LoadAdapters()
    {
        try
        {
            if (CreateDXGIFactory1(out IDXGIFactory1? factory).Failure || factory is null) return;
            using (factory)
            {
                for (uint i = 0; factory.EnumAdapters1(i, out IDXGIAdapter1? adapter).Success && adapter is not null; i++)
                {
                    using (adapter)
                    {
                        var desc = adapter.Description1;
                        var key = PerformanceCounterMath.LuidKey((uint)desc.Luid.HighPart, desc.Luid.LowPart);
                        _adapterTotals[key] = (long)(ulong)desc.DedicatedVideoMemory;
                        if (i == 0) _defaultLuid = key;
                    }
                }
            }
        }
        catch (Exception ex) when (ex is not OutOfMemoryException)
        {
            LogOnce("dxgi", $"performance: DXGI adapters unavailable ({ex.GetType().Name}: {ex.Message})");
        }
    }

    private void LogOnce(string key, string line)
    {
        if (_logged.Add(key)) _log(line);
    }

    public void Dispose()
    {
        _stop.Set();
        if (_thread.IsAlive) _thread.Join(TimeSpan.FromSeconds(2));
        _pdh?.Dispose();
        foreach (var tracked in _processes.Values) Native.CloseHandle(tracked.Handle);
        _processes.Clear();
        _stop.Dispose();
    }

    private sealed class TrackedProcess(IntPtr handle)
    {
        public IntPtr Handle { get; } = handle;
        public long Created { get; set; }
        public long? LastBusy { get; set; }
    }

    /// <summary>A PDH query over the two wildcard GPU counters. Wildcard instances are re-enumerated on every collect.</summary>
    private sealed class Pdh : IDisposable
    {
        private const uint FormatDouble = 0x00000200;
        private const uint FormatNoCap100 = 0x00008000;
        private const uint MoreData = 0x800007D2;
        private IntPtr _query;
        private readonly IntPtr _engine;
        private readonly IntPtr _memory;
        private bool _primed;

        public Pdh()
        {
            Check(Native.PdhOpenQueryW(null, IntPtr.Zero, out _query), "PdhOpenQuery");
            Check(Native.PdhAddEnglishCounterW(_query, @"\GPU Engine(*)\Utilization Percentage", IntPtr.Zero, out _engine), "GPU Engine");
            Check(Native.PdhAddEnglishCounterW(_query, @"\GPU Adapter Memory(*)\Dedicated Usage", IntPtr.Zero, out _memory), "GPU Adapter Memory");
        }

        public bool Collect(out List<(GpuEngineInstance Engine, double Percent)> engines, out List<(string Instance, double Value)> memory)
        {
            engines = [];
            memory = [];
            var status = Native.PdhCollectQueryData(_query);
            if (status != 0) throw new InvalidOperationException($"PdhCollectQueryData 0x{status:X8}");
            if (!_primed) { _primed = true; return false; } // a rate counter needs two collects
            foreach (var (name, value) in Read(_engine, FormatDouble | FormatNoCap100))
                if (PerformanceCounterMath.TryParseEngine(name, out var engine)) engines.Add((engine, value));
            memory = Read(_memory, FormatDouble);
            return true;
        }

        private static List<(string Name, double Value)> Read(IntPtr counter, uint format)
        {
            uint size = 0, count = 0;
            var status = Native.PdhGetFormattedCounterArrayW(counter, format, ref size, ref count, IntPtr.Zero);
            if (status != MoreData || size == 0) return [];
            var buffer = Marshal.AllocHGlobal((int)size);
            try
            {
                status = Native.PdhGetFormattedCounterArrayW(counter, format, ref size, ref count, buffer);
                if (status != 0) return [];
                var list = new List<(string, double)>((int)count);
                var itemSize = Marshal.SizeOf<Native.PdhFmtCounterValueItemW>();
                for (var i = 0; i < count; i++)
                {
                    var item = Marshal.PtrToStructure<Native.PdhFmtCounterValueItemW>(buffer + i * itemSize);
                    if (item.CStatus != 0) continue;
                    list.Add((Marshal.PtrToStringUni(item.Name) ?? "", item.DoubleValue));
                }
                return list;
            }
            finally { Marshal.FreeHGlobal(buffer); }
        }

        private static void Check(uint status, string what)
        {
            if (status != 0) throw new InvalidOperationException($"{what} 0x{status:X8}");
        }

        public void Dispose()
        {
            if (_query != IntPtr.Zero) Native.PdhCloseQuery(_query);
            _query = IntPtr.Zero;
        }
    }

    private static class Native
    {
        public const uint SnapProcess = 0x00000002;
        public const uint ProcessQueryLimitedInformation = 0x1000;

        [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
        public struct ProcessEntry32
        {
            public uint Size;
            public uint Usage;
            public uint ProcessId;
            public IntPtr DefaultHeapId;
            public uint ModuleId;
            public uint Threads;
            public uint ParentProcessId;
            public int PriClassBase;
            public uint Flags;
            [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)] public string ExeFile;
        }

        [StructLayout(LayoutKind.Explicit)]
        public struct PdhFmtCounterValueItemW
        {
            [FieldOffset(0)] public IntPtr Name;
            [FieldOffset(8)] public uint CStatus;
            [FieldOffset(16)] public double DoubleValue;
        }

        [DllImport("kernel32.dll", SetLastError = true)]
        public static extern bool GetSystemTimes(out ulong idle, out ulong kernel, out ulong user);
        [DllImport("kernel32.dll", SetLastError = true)]
        public static extern IntPtr OpenProcess(uint access, bool inherit, int processId);
        [DllImport("kernel32.dll", SetLastError = true)]
        public static extern bool GetProcessTimes(IntPtr process, out long creation, out long exit, out long kernel, out long user);
        [DllImport("kernel32.dll", SetLastError = true)]
        public static extern bool CloseHandle(IntPtr handle);
        [DllImport("kernel32.dll", SetLastError = true)]
        public static extern IntPtr CreateToolhelp32Snapshot(uint flags, uint processId);
        [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
        public static extern bool Process32FirstW(IntPtr snapshot, ref ProcessEntry32 entry);
        [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
        public static extern bool Process32NextW(IntPtr snapshot, ref ProcessEntry32 entry);
        [DllImport("pdh.dll", CharSet = CharSet.Unicode)]
        public static extern uint PdhOpenQueryW(string? dataSource, IntPtr userData, out IntPtr query);
        [DllImport("pdh.dll", CharSet = CharSet.Unicode)]
        public static extern uint PdhAddEnglishCounterW(IntPtr query, string path, IntPtr userData, out IntPtr counter);
        [DllImport("pdh.dll")]
        public static extern uint PdhCollectQueryData(IntPtr query);
        [DllImport("pdh.dll", CharSet = CharSet.Unicode)]
        public static extern uint PdhGetFormattedCounterArrayW(IntPtr counter, uint format, ref uint bufferSize, ref uint itemCount, IntPtr items);
        [DllImport("pdh.dll")]
        public static extern uint PdhCloseQuery(IntPtr query);
    }
}
