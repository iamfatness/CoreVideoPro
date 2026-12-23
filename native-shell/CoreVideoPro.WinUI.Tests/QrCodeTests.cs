using System.Numerics;
using System.Text;
using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>
/// The sign-in QR (platform phase 2, Task 10). Whole symbols are pinned against an independent encoder: the Python <c>qrcode</c>
/// package 8.x, byte mode, level M, the given version and mask, border 0. Each row is the row's modules as one binary number, the
/// leftmost module the most significant bit. A decode of the rendered window is in the Task 10 report (zxing-cpp).
/// </summary>
public sealed class QrCodeTests
{
    public static IEnumerable<object[]> Vectors() =>
    [
        ["https://manage.corevideo.io/activate?code=WXYZ-2345", 4, 2,
            "0x1fc61727f,0x104435841,0x175460e5d,0x175526c5d,0x175971c5d,0x105f82d41,0x1fd55557f,0x1f57d00,0x17cbca37c,0xaa1df26d,0x13c4f80d6,0x1c159f9dd,0x1d55500ba,0x1d3ba4047,0x1f46714de,0xa2921aec,0x1749295b9,0x16bc8726f,0x7cf35db6,0x109e11e3e,0x186d452b9,0x161b7ac4d,0x1171480d6,0x169ad1c9f,0x14550c7f0,0x161f915,0x1fcfb8356,0x1050aeb1c,0x1757511fa,0x175bae79f,0x17517956c,0x104ce6e94,0x1fdce95aa"],
        ["A", 1, 0,
            "0x1fce7f,0x105741,0x17445d,0x17485d,0x17595d,0x104541,0x1fd57f,0x300,0x154612,0x138846,0x85d11,0x150c44,0x14d555,0x1eaa,0x1fc2ef,0x104bb8,0x175aed,0x174046,0x175911,0x104c46,0x1fd157"],
        ["https://manage.corevideo.io/activate?code=BCDF-GHJK&x=0123456789abcdef0123456789abcdef0123456789", 7, 5,
            "0x1fc263e5d17f,0x1059a4142241,0x175c2aa2e25d,0x175834af5b5d,0x1741ebf3ef5d,0x104309194041,0x1fd55555557f,0x1fc31bfe00,0x10578bf4c2ce,0x1bbd96ff5d62,0x1c4df6d4acee,0x15833c348b8c,0x1dfe85309e42,0x733e0c1bb13,0x864bff54ed4,0xb3d0db48644,0xce0b5b428ca,0x1bb788eaf39f,0x146404ba90b3,0x120a4bcc217,0xff997f433fa,0xd1b2b19451c,0xb5f35533156,0x1f1c1d15f11c,0x3f47ff5b5f1,0x18070e6979ad,0xdcd1d868d22,0x192e3aff5efd,0x105c4ab6e050,0x1fa541fa5063,0xd738df373f7,0x1ca26f23524e,0x10607f8ea0e2,0xa885fadf792,0x14ae9870584,0xf11ecb0af55,0x135c0ff57bf1,0x125b13ef1f,0x1fcf5b584b56,0x1043491eeb1e,0x174605f08ff8,0x1747451b5995,0x174d6b5838d5,0x104ccd648cac,0x1fd15a11226a"],
    ];

    [Theory]
    [MemberData(nameof(Vectors))]
    public void Symbols_match_an_independent_encoder_module_for_module(string text, int version, int mask, string rows)
    {
        var symbol = QrCode.Encode(Encoding.UTF8.GetBytes(text), version, mask);
        var expected = rows.Split(',').Select(r => BigInteger.Parse("0" + r[2..], System.Globalization.NumberStyles.HexNumber)).ToArray();

        Assert.Equal(version * 4 + 17, symbol.Size);
        Assert.Equal(symbol.Size, expected.Length);
        for (var y = 0; y < symbol.Size; y++)
        {
            for (var x = 0; x < symbol.Size; x++)
            {
                var dark = ((expected[y] >> (symbol.Size - 1 - x)) & 1) == 1;
                Assert.True(dark == symbol[y, x], $"module ({x},{y}) of '{text}' differs");
            }
        }
    }

    [Fact]
    public void Activate_link_picks_the_smallest_version_and_never_prints_the_code()
    {
        var symbol = QrCode.Encode("https://manage.corevideo.io/activate?code=WXYZ-2345");
        Assert.Equal(4, symbol.Version); // 51 bytes; version 3 at level M holds 42
        Assert.Equal(42, QrCode.Capacity(3));
        Assert.Equal(62, QrCode.Capacity(4));
        Assert.InRange(symbol.Mask, 0, 7);
        Assert.DoesNotContain("WXYZ", symbol.ToString(), StringComparison.Ordinal);
        Assert.Throws<ArgumentException>(() => QrCode.Encode(new string('x', QrCode.Capacity(QrCode.MaxVersion) + 1)));
    }
}
