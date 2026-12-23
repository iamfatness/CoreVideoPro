using System.Text;

namespace CoreVideoPro.WinUI.Services;

/// <summary>
/// A minimal QR Code encoder (ISO/IEC 18004), written for the sign-in window's QR of <c>verification_uri_complete</c> (platform phase
/// 2, Task 10). Byte mode, error correction level M (about 15 % of the symbol can be lost), versions 1 to 10 (up to 213 bytes), the
/// mask with the lowest standard penalty. No dependency: the payload is one short URL, and a package would add a notices entry and a
/// download for 300 lines of well-specified arithmetic. <c>QrCodeTests</c> pins whole symbols against an independent encoder.
/// The payload embeds the user code: it is drawn on screen only, never logged, and <see cref="ToString"/> does not print it.
/// </summary>
public sealed class QrCode
{
    public const int MinVersion = 1;
    public const int MaxVersion = 10;

    // Level M, indexed by version (index 0 unused): error correction codewords per block, and the number of blocks.
    private static readonly int[] EccPerBlock = [-1, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26];
    private static readonly int[] BlockCount = [-1, 1, 1, 1, 2, 2, 4, 4, 4, 5, 5];
    private const int FormatBitsM = 0; // the two error correction bits for level M

    private readonly bool[,] _modules;
    private readonly bool[,] _function;

    private QrCode(int version)
    {
        Version = version;
        Size = version * 4 + 17;
        _modules = new bool[Size, Size];
        _function = new bool[Size, Size];
    }

    public int Version { get; }

    /// <summary>Modules per side (21 for version 1, 4 more per version). The four-module quiet zone is the renderer's.</summary>
    public int Size { get; }

    public int Mask { get; private set; }

    /// <summary>True for a dark module, at <paramref name="row"/>, <paramref name="column"/>.</summary>
    public bool this[int row, int column] => _modules[row, column];

    /// <summary>The smallest symbol that holds <paramref name="text"/> as UTF-8, with the best mask. Throws when it needs more than version 10.</summary>
    public static QrCode Encode(string text)
    {
        ArgumentNullException.ThrowIfNull(text);
        var data = Encoding.UTF8.GetBytes(text);
        for (var version = MinVersion; version <= MaxVersion; version++)
        {
            if (data.Length <= Capacity(version)) return Encode(data, version, mask: null);
        }
        throw new ArgumentException($"The text needs more than a version {MaxVersion} symbol.", nameof(text));
    }

    /// <summary>Data bytes a version holds in byte mode at level M.</summary>
    public static int Capacity(int version)
    {
        var bits = DataCodewords(version) * 8 - 4 - CountBits(version);
        return bits / 8;
    }

    /// <summary>One version and, when given, one mask (0..7); for tests against a reference encoder.</summary>
    internal static QrCode Encode(byte[] data, int version, int? mask)
    {
        if (version is < MinVersion or > MaxVersion) throw new ArgumentOutOfRangeException(nameof(version));
        if (data.Length > Capacity(version)) throw new ArgumentException("Too much data for this version.", nameof(data));
        var codewords = AddErrorCorrection(DataCodewordsFor(data, version), version);

        var symbol = new QrCode(version);
        symbol.DrawFunctionPatterns();
        symbol.DrawCodewords(codewords);

        if (mask is { } fixedMask)
        {
            symbol.ApplyMask(fixedMask);
            symbol.DrawFormatBits(fixedMask);
            symbol.Mask = fixedMask;
            return symbol;
        }

        var best = 0;
        var bestPenalty = int.MaxValue;
        for (var candidate = 0; candidate < 8; candidate++)
        {
            symbol.ApplyMask(candidate);
            symbol.DrawFormatBits(candidate);
            var penalty = symbol.Penalty();
            if (penalty < bestPenalty)
            {
                best = candidate;
                bestPenalty = penalty;
            }
            symbol.ApplyMask(candidate); // XOR again: undone
        }
        symbol.ApplyMask(best);
        symbol.DrawFormatBits(best);
        symbol.Mask = best;
        return symbol;
    }

    public override string ToString() => $"QrCode {{ Version = {Version}, Size = {Size}, Mask = {Mask}, Payload = <redacted> }}";

    // ---- data ------------------------------------------------------------------------------------------------------------------

    private static int CountBits(int version) => version <= 9 ? 8 : 16;

    private static int RawDataModules(int version)
    {
        var result = (16 * version + 128) * version + 64;
        if (version >= 2)
        {
            var align = version / 7 + 2;
            result -= (25 * align - 10) * align - 55;
            if (version >= 7) result -= 36;
        }
        return result;
    }

    private static int DataCodewords(int version) => RawDataModules(version) / 8 - EccPerBlock[version] * BlockCount[version];

    private static byte[] DataCodewordsFor(byte[] data, int version)
    {
        var bits = new List<bool>();
        void Append(int value, int length)
        {
            for (var i = length - 1; i >= 0; i--) bits.Add(((value >> i) & 1) != 0);
        }

        Append(0b0100, 4); // byte mode
        Append(data.Length, CountBits(version));
        foreach (var b in data) Append(b, 8);

        var capacity = DataCodewords(version) * 8;
        Append(0, Math.Min(4, capacity - bits.Count)); // terminator
        Append(0, (8 - bits.Count % 8) % 8);
        for (var pad = 0xEC; bits.Count < capacity; pad ^= 0xEC ^ 0x11) Append(pad, 8);

        var result = new byte[bits.Count / 8];
        for (var i = 0; i < bits.Count; i++)
        {
            if (bits[i]) result[i >> 3] |= (byte)(0x80 >> (i & 7));
        }
        return result;
    }

    /// <summary>Splits the data into blocks, adds each block's Reed-Solomon codewords, and interleaves them.</summary>
    private static byte[] AddErrorCorrection(byte[] data, int version)
    {
        var blocks = BlockCount[version];
        var eccLength = EccPerBlock[version];
        var raw = RawDataModules(version) / 8;
        var shortBlocks = blocks - raw % blocks;
        var shortDataLength = raw / blocks - eccLength;
        var divisor = ReedSolomonDivisor(eccLength);

        var dataBlocks = new List<byte[]>();
        var eccBlocks = new List<byte[]>();
        for (int i = 0, offset = 0; i < blocks; i++)
        {
            var length = shortDataLength + (i < shortBlocks ? 0 : 1);
            var block = data.AsSpan(offset, length).ToArray();
            offset += length;
            dataBlocks.Add(block);
            eccBlocks.Add(ReedSolomonRemainder(block, divisor));
        }

        var result = new List<byte>(raw);
        for (var i = 0; i <= shortDataLength; i++)
        {
            foreach (var block in dataBlocks)
            {
                if (i < block.Length) result.Add(block[i]);
            }
        }
        for (var i = 0; i < eccLength; i++)
        {
            foreach (var block in eccBlocks) result.Add(block[i]);
        }
        return [.. result];
    }

    private static byte[] ReedSolomonDivisor(int degree)
    {
        var result = new byte[degree];
        result[degree - 1] = 1;
        var root = 1;
        for (var i = 0; i < degree; i++)
        {
            for (var j = 0; j < degree; j++)
            {
                result[j] = Multiply(result[j], root);
                if (j + 1 < degree) result[j] ^= result[j + 1];
            }
            root = Multiply(root, 0x02);
        }
        return result;
    }

    private static byte[] ReedSolomonRemainder(byte[] data, byte[] divisor)
    {
        var result = new byte[divisor.Length];
        foreach (var b in data)
        {
            var factor = b ^ result[0];
            Array.Copy(result, 1, result, 0, result.Length - 1);
            result[^1] = 0;
            for (var i = 0; i < result.Length; i++) result[i] ^= Multiply(divisor[i], factor);
        }
        return result;
    }

    /// <summary>Multiplication in GF(2^8) modulo x^8 + x^4 + x^3 + x^2 + 1.</summary>
    private static byte Multiply(int x, int y)
    {
        var z = 0;
        for (var i = 7; i >= 0; i--)
        {
            z = (z << 1) ^ ((z >> 7) * 0x11D);
            z ^= ((y >> i) & 1) * x;
        }
        return (byte)z;
    }

    // ---- the symbol ------------------------------------------------------------------------------------------------------------

    private void Set(int x, int y, bool dark)
    {
        _modules[y, x] = dark;
        _function[y, x] = true;
    }

    private void DrawFunctionPatterns()
    {
        for (var i = 0; i < Size; i++)
        {
            Set(6, i, i % 2 == 0);
            Set(i, 6, i % 2 == 0);
        }
        DrawFinder(3, 3);
        DrawFinder(Size - 4, 3);
        DrawFinder(3, Size - 4);

        var positions = AlignmentPositions();
        for (var i = 0; i < positions.Length; i++)
        {
            for (var j = 0; j < positions.Length; j++)
            {
                var corner = (i == 0 && j == 0) || (i == 0 && j == positions.Length - 1) || (i == positions.Length - 1 && j == 0);
                if (!corner) DrawAlignment(positions[i], positions[j]);
            }
        }

        DrawFormatBits(0); // reserves the format areas; redrawn with the real mask
        DrawVersion();
    }

    private void DrawFinder(int cx, int cy)
    {
        for (var dy = -4; dy <= 4; dy++)
        {
            for (var dx = -4; dx <= 4; dx++)
            {
                var distance = Math.Max(Math.Abs(dx), Math.Abs(dy));
                int x = cx + dx, y = cy + dy;
                if (x >= 0 && x < Size && y >= 0 && y < Size) Set(x, y, distance != 2 && distance != 4);
            }
        }
    }

    private void DrawAlignment(int cx, int cy)
    {
        for (var dy = -2; dy <= 2; dy++)
        {
            for (var dx = -2; dx <= 2; dx++) Set(cx + dx, cy + dy, Math.Max(Math.Abs(dx), Math.Abs(dy)) != 1);
        }
    }

    private int[] AlignmentPositions()
    {
        if (Version == 1) return [];
        var count = Version / 7 + 2;
        var step = (Version * 4 + count * 2 + 1) / (count * 2 - 2) * 2;
        var result = new int[count];
        result[0] = 6;
        for (int i = count - 1, position = Size - 7; i >= 1; i--, position -= step) result[i] = position;
        return result;
    }

    private void DrawFormatBits(int mask)
    {
        var data = FormatBitsM << 3 | mask;
        var remainder = data;
        for (var i = 0; i < 10; i++) remainder = (remainder << 1) ^ ((remainder >> 9) * 0x537);
        var bits = (data << 10 | remainder) ^ 0x5412;
        bool Bit(int i) => ((bits >> i) & 1) != 0;

        for (var i = 0; i <= 5; i++) Set(8, i, Bit(i));
        Set(8, 7, Bit(6));
        Set(8, 8, Bit(7));
        Set(7, 8, Bit(8));
        for (var i = 9; i < 15; i++) Set(14 - i, 8, Bit(i));
        for (var i = 0; i < 8; i++) Set(Size - 1 - i, 8, Bit(i));
        for (var i = 8; i < 15; i++) Set(8, Size - 15 + i, Bit(i));
        Set(8, Size - 8, true); // the dark module
    }

    private void DrawVersion()
    {
        if (Version < 7) return;
        var remainder = Version;
        for (var i = 0; i < 12; i++) remainder = (remainder << 1) ^ ((remainder >> 11) * 0x1F25);
        var bits = Version << 12 | remainder;
        for (var i = 0; i < 18; i++)
        {
            var dark = ((bits >> i) & 1) != 0;
            int a = Size - 11 + i % 3, b = i / 3;
            Set(a, b, dark);
            Set(b, a, dark);
        }
    }

    private void DrawCodewords(byte[] codewords)
    {
        var i = 0;
        for (var right = Size - 1; right >= 1; right -= 2)
        {
            if (right == 6) right = 5; // the vertical timing pattern
            for (var vertical = 0; vertical < Size; vertical++)
            {
                for (var j = 0; j < 2; j++)
                {
                    var x = right - j;
                    var upward = ((right + 1) & 2) == 0;
                    var y = upward ? Size - 1 - vertical : vertical;
                    if (_function[y, x] || i >= codewords.Length * 8) continue;
                    _modules[y, x] = ((codewords[i >> 3] >> (7 - (i & 7))) & 1) != 0;
                    i++;
                }
            }
        }
    }

    private void ApplyMask(int mask)
    {
        for (var y = 0; y < Size; y++)
        {
            for (var x = 0; x < Size; x++)
            {
                var invert = mask switch
                {
                    0 => (x + y) % 2 == 0,
                    1 => y % 2 == 0,
                    2 => x % 3 == 0,
                    3 => (x + y) % 3 == 0,
                    4 => (x / 3 + y / 2) % 2 == 0,
                    5 => x * y % 2 + x * y % 3 == 0,
                    6 => (x * y % 2 + x * y % 3) % 2 == 0,
                    _ => ((x + y) % 2 + x * y % 3) % 2 == 0,
                };
                if (invert && !_function[y, x]) _modules[y, x] = !_modules[y, x];
            }
        }
    }

    /// <summary>The standard mask penalty: runs of five or more, 2x2 blocks, finder-like patterns, and dark/light balance.</summary>
    private int Penalty()
    {
        var penalty = 0;
        for (var pass = 0; pass < 2; pass++)
        {
            for (var a = 0; a < Size; a++)
            {
                var run = 1;
                for (var b = 1; b < Size; b++)
                {
                    if (Module(pass, a, b) == Module(pass, a, b - 1))
                    {
                        run++;
                        if (b == Size - 1 && run >= 5) penalty += run - 2;
                    }
                    else
                    {
                        if (run >= 5) penalty += run - 2;
                        run = 1;
                    }
                }
                for (var b = 0; b + 10 < Size; b++)
                {
                    if (FinderLike(pass, a, b, lightFirst: false) || FinderLike(pass, a, b, lightFirst: true)) penalty += 40;
                }
            }
        }

        for (var y = 0; y + 1 < Size; y++)
        {
            for (var x = 0; x + 1 < Size; x++)
            {
                var c = _modules[y, x];
                if (c == _modules[y, x + 1] && c == _modules[y + 1, x] && c == _modules[y + 1, x + 1]) penalty += 3;
            }
        }

        var dark = 0;
        foreach (var m in _modules) if (m) dark++;
        var total = Size * Size;
        var k = (Math.Abs(dark * 20 - total * 10) + total - 1) / total - 1;
        return penalty + Math.Max(0, k) * 10;
    }

    /// <summary>Row <paramref name="a"/> (pass 0) or column <paramref name="a"/> (pass 1), position <paramref name="b"/>.</summary>
    private bool Module(int pass, int a, int b) => pass == 0 ? _modules[a, b] : _modules[b, a];

    private static readonly bool[] Finder = [true, false, true, true, true, false, true];

    /// <summary>1:1:3:1:1 with four light modules after it (or before it).</summary>
    private bool FinderLike(int pass, int a, int start, bool lightFirst)
    {
        var finderAt = lightFirst ? start + 4 : start;
        var lightAt = lightFirst ? start : start + 7;
        for (var i = 0; i < 7; i++)
        {
            if (Module(pass, a, finderAt + i) != Finder[i]) return false;
        }
        for (var i = 0; i < 4; i++)
        {
            if (Module(pass, a, lightAt + i)) return false;
        }
        return true;
    }
}
