// Glass-to-glass latency harness (#1572): the parts PowerShell cannot do fast or at all.
// Loaded by latency-harness.ps1 with Add-Type (Windows PowerShell 5.1, so C# 5: no string
// interpolation, no expression bodies, no out var). Method: docs/reference/latency-measurement.md.
//
//   CoreClient  drives the harness's OWN headless media core over its JSON-line pipe.
//   Recorder    polls the vcam slot and the engine's ISO ring on one thread, stamps each new
//               picture with QueryPerformanceCounter and writes the two counter rows of its Y
//               plane to samples.bin; latency_judge.py decodes and joins them.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.MemoryMappedFiles;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Web.Script.Serialization;

namespace CvpLatency
{
    public static class Qpc
    {
        [DllImport("kernel32.dll")] static extern bool QueryPerformanceCounter(out long value);
        [DllImport("kernel32.dll")] static extern bool QueryPerformanceFrequency(out long value);
        [DllImport("winmm.dll")] public static extern uint timeBeginPeriod(uint period);
        [DllImport("winmm.dll")] public static extern uint timeEndPeriod(uint period);
        [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
        public static extern IntPtr CreateWaitableTimerExW(IntPtr attributes, string name, uint flags, uint access);
        [DllImport("kernel32.dll", SetLastError = true)]
        public static extern bool SetWaitableTimer(IntPtr timer, ref long due, int period, IntPtr completion, IntPtr argument, bool resume);
        [DllImport("kernel32.dll")] public static extern uint WaitForSingleObject(IntPtr handle, uint milliseconds);
        [DllImport("kernel32.dll")] public static extern bool CloseHandle(IntPtr handle);
        public const uint HighResolutionTimer = 0x2, TimerAllAccess = 0x1F0003;
        public static long Now() { long v; QueryPerformanceCounter(out v); return v; }
        public static long Frequency() { long v; QueryPerformanceFrequency(out v); return v; }
    }

    public static class CounterRows
    {
        // Same rows as latency_judge.counter_rows: the middle of each 32-row band of a 1080-line
        // Program, scaled for a smaller picture.
        public static int Top(int height) { return (int)(16.0 * height / 1080.0); }
        public static int Bottom(int height) { return height - 1 - Top(height); }
    }

    public sealed class CoreClient : IDisposable
    {
        readonly Process process;
        readonly Thread stdoutThread, stderrThread;
        readonly object gate = new object(), stdinGate = new object();
        readonly Dictionary<string, string> replies = new Dictionary<string, string>();
        readonly JavaScriptSerializer json = new JavaScriptSerializer();
        int next, linesRead;
        public int LinesRead { get { return linesRead; } }
        volatile string lastReply;
        public string LastReply { get { return lastReply; } }
        bool closed;

        public CoreClient(string exe, IDictionary<string, string> environment, string stderrPath)
        {
            json.MaxJsonLength = int.MaxValue;
            json.RecursionLimit = 1000;
            var start = new ProcessStartInfo(exe);
            start.UseShellExecute = false;
            start.CreateNoWindow = true;
            start.RedirectStandardInput = true;
            start.RedirectStandardOutput = true;
            start.RedirectStandardError = true;
            start.StandardOutputEncoding = new UTF8Encoding(false);
            start.StandardErrorEncoding = new UTF8Encoding(false);
            start.WorkingDirectory = Path.GetDirectoryName(exe);
            var inherited = new List<string>();
            foreach (System.Collections.DictionaryEntry entry in start.EnvironmentVariables) inherited.Add((string)entry.Key);
            foreach (var name in inherited)
                if (name.ToUpperInvariant().StartsWith("COREVIDEO_")) start.EnvironmentVariables.Remove(name);
            foreach (var pair in environment) start.EnvironmentVariables[pair.Key] = pair.Value;
            // .NET Framework opens the child's stdin writer in Console.InputEncoding with AutoFlush, so a
            // UTF-8 console writes a byte-order mark before our first line and the core refuses that line
            // ("Invalid JSON value"). Start under a BOM-less encoding, then send one empty line to
            // absorb a mark the console could not be switched from.
            Encoding consoleInput = null;
            try { consoleInput = Console.InputEncoding; Console.InputEncoding = new UTF8Encoding(false); }
            catch (IOException) { consoleInput = null; }
            try { process = Process.Start(start); }
            finally { if (consoleInput != null) try { Console.InputEncoding = consoleInput; } catch (IOException) { } }
            var newline = new byte[] { (byte)'\n' };
            process.StandardInput.BaseStream.Write(newline, 0, 1);
            process.StandardInput.BaseStream.Flush();
            var stderrFile = new StreamWriter(stderrPath, false, new UTF8Encoding(false));
            stderrThread = new Thread(() =>
            {
                string line;
                while ((line = process.StandardError.ReadLine()) != null) stderrFile.WriteLine(line);
                stderrFile.Dispose();
            });
            stderrThread.IsBackground = true;
            stderrThread.Start();
            var idPattern = new Regex("\"id\"\\s*:\\s*\"(lat-\\d+)\"");
            stdoutThread = new Thread(() =>
            {
                string line;
                while ((line = process.StandardOutput.ReadLine()) != null)
                {
                    Interlocked.Increment(ref linesRead);
                    if (line.Contains("\"ok\":false") || line.Contains("lat-")) lastReply = line.Length > 600 ? line.Substring(0, 600) : line;
                    var match = idPattern.Match(line);
                    if (!match.Success) continue;  // events and snapshots pushed without a request
                    lock (gate) { replies[match.Groups[1].Value] = line; Monitor.PulseAll(gate); }
                }
                lock (gate) { closed = true; Monitor.PulseAll(gate); }
            });
            stdoutThread.IsBackground = true;
            stdoutThread.Start();
        }

        public int Pid { get { return process.Id; } }
        public bool HasExited { get { return process.HasExited; } }

        // `body` is one JSON object without an id; returns the parsed reply.
        public object Request(string body, int timeoutMs)
        {
            string id;
            lock (gate) { id = "lat-" + (++next); }
            var trimmed = body.Trim();
            if (!trimmed.StartsWith("{")) throw new ArgumentException("request must be a JSON object");
            var line = "{\"id\":\"" + id + "\"," + trimmed.Substring(1);
            if (trimmed == "{}") line = "{\"id\":\"" + id + "\"}";
            // Raw UTF-8 bytes on the base stream: the StreamWriter would follow the console's
            // encoding and can open with a byte-order mark, which the core refuses as a malformed line.
            var bytes = new UTF8Encoding(false).GetBytes(line + "\n");
            lock (stdinGate)
            {
                process.StandardInput.BaseStream.Write(bytes, 0, bytes.Length);
                process.StandardInput.BaseStream.Flush();
            }
            var deadline = DateTime.UtcNow.AddMilliseconds(timeoutMs);
            lock (gate)
            {
                while (!replies.ContainsKey(id))
                {
                    if (closed) throw new InvalidOperationException("the media core exited");
                    var left = deadline - DateTime.UtcNow;
                    if (left <= TimeSpan.Zero)
                        throw new TimeoutException("no reply to " + Describe(trimmed) +
                            (lastReply != null && lastReply.Contains("\"ok\":false") ? " (last refusal: " + lastReply + ")" : ""));
                    Monitor.Wait(gate, left);
                }
                var reply = replies[id];
                replies.Remove(id);
                return json.DeserializeObject(reply);
            }
        }

        static string Describe(string body)
        {
            var match = Regex.Match(body, "\"type\"\\s*:\\s*\"([^\"]+)\"");
            return match.Success ? match.Groups[1].Value : "request";
        }

        // Stdin EOF lets the core stop cleanly (the delivery trace is finalized only then).
        public bool Close(int timeoutMs)
        {
            try { process.StandardInput.BaseStream.Close(); } catch (IOException) { }
            if (process.WaitForExit(timeoutMs)) { stderrThread.Join(2000); return true; }
            process.Kill();  // only the process this client started
            process.WaitForExit(5000);
            return false;
        }

        public void Dispose() { if (!process.HasExited) Close(10000); process.Dispose(); }
    }

    // A read-only view; Marshal reads, no unsafe code.
    sealed class View : IDisposable
    {
        readonly MemoryMappedFile file;
        readonly MemoryMappedViewAccessor accessor;
        readonly FileStream stream;
        public readonly IntPtr Base;
        public readonly long Size;

        View(MemoryMappedFile file, MemoryMappedViewAccessor accessor, FileStream stream, long size)
        {
            this.file = file; this.accessor = accessor; this.stream = stream; Size = size;
            Base = accessor.SafeMemoryMappedViewHandle.DangerousGetHandle() + (int)accessor.PointerOffset;
        }

        public static View OfFile(string path)
        {
            if (!File.Exists(path)) return null;
            var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            if (stream.Length == 0) { stream.Dispose(); return null; }
            var file = MemoryMappedFile.CreateFromFile(stream, null, 0, MemoryMappedFileAccess.Read, null, HandleInheritability.None, true);
            var accessor = file.CreateViewAccessor(0, 0, MemoryMappedFileAccess.Read);
            return new View(file, accessor, stream, stream.Length);
        }

        public static View OfSection(string name, long size)
        {
            MemoryMappedFile file;
            try { file = MemoryMappedFile.OpenExisting(name, MemoryMappedFileRights.Read); }
            catch (FileNotFoundException) { return null; }
            var accessor = file.CreateViewAccessor(0, size, MemoryMappedFileAccess.Read);
            return new View(file, accessor, null, size);
        }

        public uint U32(long offset) { return (uint)Marshal.ReadInt32(Base, (int)offset); }
        public int I32(long offset) { return Marshal.ReadInt32(Base, (int)offset); }
        public long I64(long offset) { return Marshal.ReadInt64(Base, (int)offset); }
        public byte[] Bytes(long offset, int length)
        {
            var result = new byte[length];
            Marshal.Copy(new IntPtr(Base.ToInt64() + offset), result, 0, length);
            return result;
        }

        public void Dispose()
        {
            accessor.Dispose(); file.Dispose();
            if (stream != null) stream.Dispose();
        }
    }

    public sealed class Recorder : IDisposable
    {
        public const uint VcamMagic = 0x43564643, SidecarMagic = 0x43565431, IsoMagic = 0x43564952;
        public const int IsoSlots = 4, IsoHeaderBytes = 24, IsoSlotBytes = 32;
        public const long IsoPayload = 1920L * 1088 * 3 / 2;
        public const long IsoStride = IsoSlotBytes + IsoPayload;
        public const long IsoBytes = IsoHeaderBytes + IsoSlots * IsoStride;
        public const byte KindVcam = 1, KindArrival = 2;

        readonly string vcamFolder, isoName;
        readonly BinaryWriter samples;
        View pixels, sidecar, ring;
        uint lastVcamSeq = 1;  // odd: nothing read yet
        uint ringEpoch;
        long ringNext = -1, ringAttempts;
        public readonly List<float> PollGapsMs = new List<float>();
        public int VcamPictures, Arrivals;

        public Recorder(string vcamFolder, string isoName, string samplesPath)
        {
            this.vcamFolder = vcamFolder;
            this.isoName = isoName;
            samples = new BinaryWriter(File.Create(samplesPath));
            samples.Write(Encoding.ASCII.GetBytes("CVLAT1\0\0"));
            samples.Write(Qpc.Frequency());
        }

        public bool RingOpen { get { return ring != null; } }

        void Write(byte kind, long qpc, long a, long b, long c, long d, int width, int height, byte[] rows)
        {
            samples.Write(kind); samples.Write(qpc);
            samples.Write(a); samples.Write(b); samples.Write(c); samples.Write(d);
            samples.Write(width); samples.Write(height); samples.Write(rows.Length); samples.Write(rows);
        }

        static byte[] Rows(View view, long yPlane, int width, int height)
        {
            var top = view.Bytes(yPlane + (long)CounterRows.Top(height) * width, width);
            var bottom = view.Bytes(yPlane + (long)CounterRows.Bottom(height) * width, width);
            var rows = new byte[width * 2];
            Buffer.BlockCopy(top, 0, rows, 0, width);
            Buffer.BlockCopy(bottom, 0, rows, width, width);
            return rows;
        }

        // The vcam slot: 32-byte header (magic, seq, w, h, fps, byteLen, frameNumber) + NV12.
        public bool PollVcam(long now, bool record)
        {
            if (pixels == null)
            {
                pixels = View.OfFile(Path.Combine(vcamFolder, "vcam-frame.shm"));
                if (pixels == null) return false;
            }
            if (sidecar == null) sidecar = View.OfFile(Path.Combine(vcamFolder, "vcam-correlation-v1.shm"));
            var seq = pixels.U32(4);
            if ((seq & 1) != 0 || seq == lastVcamSeq) return false;
            if (pixels.U32(0) != VcamMagic) return false;
            int width = pixels.I32(8), height = pixels.I32(12);
            var byteLen = pixels.U32(20);
            var frameNumber = pixels.I64(24);
            if (width < 64 || height < 64 || byteLen == 0 || 32L + (long)width * height > pixels.Size) return false;
            var rows = Rows(pixels, 32, width, height);
            long sideSeq = -1, delivered = 0, published = 0;
            if (sidecar != null && sidecar.U32(0) == SidecarMagic)
            {
                var s1 = sidecar.U32(8);
                var pixelSeq = sidecar.U32(12);
                var program = sidecar.I64(40);
                delivered = sidecar.I64(48);
                published = sidecar.I64(56);
                if ((s1 & 1) == 0 && sidecar.U32(8) == s1 && pixelSeq == seq) sideSeq = program;
            }
            if (pixels.U32(4) != seq) return false;  // torn: take the next one
            lastVcamSeq = seq;
            if (record)
            {
                Write(KindVcam, now, frameNumber, sideSeq, delivered, published, width, height, rows);
                VcamPictures++;
            }
            return true;
        }

        // The engine's ISO ring (native/zoom-engine/shared/iso-video-ring.h): every picture with the
        // engine's capture stamp (onRawDataFrameReceived, steady clock 100 ns).
        public int PollRing(long now, bool record)
        {
            if (ring == null)
            {
                if (ringAttempts++ % 50 != 0) return 0;
                ring = View.OfSection(isoName, IsoBytes);
                if (ring == null) return 0;
            }
            if (ring.U32(0) != IsoMagic || ring.U32(12) != IsoSlots) return 0;
            var epoch = ring.U32(8);
            long written = ring.U32(16);
            if (epoch == 0) return 0;
            if (epoch != ringEpoch) { ringEpoch = epoch; ringNext = written; return 0; }
            var taken = 0;
            for (var index = Math.Max(ringNext, written - IsoSlots); index < written; index++)
            {
                var slot = IsoHeaderBytes + (index % IsoSlots) * IsoStride;
                var publication = ring.U32(slot);
                if (publication != (uint)(index * 2 + 2)) continue;
                var captured = ring.I64(slot + 8);
                int width = ring.I32(slot + 20), height = ring.I32(slot + 24);
                if (width < 64 || height < 64 || (long)width * height * 3 / 2 > IsoPayload) continue;
                var rows = Rows(ring, slot + IsoSlotBytes, width, height);
                if (ring.U32(slot) != publication) continue;  // overwritten during the read
                if (record) { Write(KindArrival, now, captured, index, 0, 0, width, height, rows); Arrivals++; }
                taken++;
            }
            ringNext = Math.Max(ringNext, written);
            return taken;
        }

        // Poll both sources until `seconds` pass; one thread, one clock. Waits 0.5 ms on a
        // high-resolution waitable timer between polls (Sleep(1) at a 1 ms timer period if the
        // system has none); pollGapMs in the report is the resolution actually achieved.
        public void Run(double seconds, bool record)
        {
            var frequency = Qpc.Frequency();
            var end = Qpc.Now() + (long)(seconds * frequency);
            var timer = Qpc.CreateWaitableTimerExW(IntPtr.Zero, null, Qpc.HighResolutionTimer, Qpc.TimerAllAccess);
            Qpc.timeBeginPeriod(1);
            try
            {
                var last = Qpc.Now();
                while (true)
                {
                    var now = Qpc.Now();
                    if (now >= end) break;
                    if (record) PollGapsMs.Add((float)((now - last) * 1000.0 / frequency));
                    last = now;
                    PollVcam(now, record);
                    PollRing(now, record);
                    long due = -5000;  // 0.5 ms, relative, 100 ns units
                    if (timer == IntPtr.Zero || !Qpc.SetWaitableTimer(timer, ref due, 0, IntPtr.Zero, IntPtr.Zero, false) ||
                        Qpc.WaitForSingleObject(timer, 100) != 0)
                        Thread.Sleep(1);
                }
            }
            finally
            {
                Qpc.timeEndPeriod(1);
                if (timer != IntPtr.Zero) Qpc.CloseHandle(timer);
            }
        }

        public void WritePollGaps(string path)
        {
            using (var sink = new BinaryWriter(File.Create(path)))
                foreach (var gap in PollGapsMs) sink.Write(gap);
        }

        public void Dispose()
        {
            samples.Dispose();
            foreach (var view in new[] { pixels, sidecar, ring }) if (view != null) view.Dispose();
        }
    }
}
