namespace CoreVideoPro.MediaCore.Services;

/// <summary>Which incarnation of the media core a fact came from. A local supervisor takes the next generation at every spawn; a hosted
/// one (EngineHost) sees the core only through its pid, so a new pid is a new generation. A resource fact carries the generation of the core
/// that wrote it, so the shell can drop a late fact from a core that has since been replaced (W4 Task 4.5, fix round 2).</summary>
public sealed class CoreGenerationCounter
{
    private readonly object _gate = new();
    private int _current;
    private int _pid;

    /// <summary>The newest generation; 0 before any core.</summary>
    public int Current { get { lock (_gate) return _current; } }

    /// <summary>A new core process was spawned.</summary>
    public int Next() { lock (_gate) return ++_current; }

    /// <summary>A hosted core was observed with this pid; a different (non-zero) pid than before is a new generation.</summary>
    public int ObservePid(int pid)
    {
        lock (_gate)
        {
            if (pid != 0 && pid != _pid) { _pid = pid; ++_current; }
            return _current;
        }
    }
}
