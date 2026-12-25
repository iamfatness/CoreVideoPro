using CoreVideoPro.WinUI.Services;
using Xunit;

namespace CoreVideoPro.WinUI.Tests;

/// <summary>#1573: the release build's licence policy is dev, dormant (launch gate off) or enforced, and only when the compile
/// constants and the assembly stamp agree.</summary>
public class BuildLicencePolicyTests
{
    [Theory]
    [InlineData(true, false, "enforced", "enforced")]
    [InlineData(false, false, "dev", "dev")]
    [InlineData(false, true, "dormant", "dormant")]
    [InlineData(false, true, "enforced", "mismatch")]
    [InlineData(true, false, "dormant", "mismatch")]
    [InlineData(false, false, "dormant", "mismatch")]
    [InlineData(false, true, "dev", "mismatch")]
    [InlineData(true, false, null, "mismatch")]
    public void Enforcement_is_named_only_when_constants_and_stamp_agree(bool enforced, bool dormant, string? stamp, string expected) =>
        Assert.Equal(expected, BuildLicencePolicy.EnforcementFor(enforced, dormant, stamp));

    [Fact]
    public void Gate_off_line_names_a_release_build() =>
        Assert.Equal("licence: release build, launch gate off", AppLaunchHost.GateOffLine);

    [Fact]
    public void This_test_build_follows_LicenceGate_props()
    {
        // The tests build without the dev property, so this assembly is a release build with the gate LicenceGate.props sets.
        var expected = ExpectedEnforcement();
        Assert.Equal(expected, BuildLicencePolicy.Enforcement);
        Assert.Equal(expected, BuildLicencePolicy.AssemblyStamp);
        Assert.Equal(expected == "enforced", BuildLicencePolicy.Enforced);
        Assert.Equal(expected == "dormant", BuildLicencePolicy.Dormant);
        Assert.Equal(expected == "dormant" ? AppLaunchHost.GateOffLine : AppLaunchHost.DevBuildLine, BuildLicencePolicy.NotEnforcedLine);
    }

    /// <summary><c>enforced</c> or <c>dormant</c>: what native-shell\LicenceGate.props asks a release build for.</summary>
    internal static string ExpectedEnforcement()
    {
        var dir = new DirectoryInfo(AppContext.BaseDirectory);
        while (dir is not null && !File.Exists(Path.Combine(dir.FullName, "native-shell", "LicenceGate.props"))) dir = dir.Parent;
        Assert.NotNull(dir);
        var props = System.Xml.Linq.XDocument.Load(Path.Combine(dir!.FullName, "native-shell", "LicenceGate.props"));
        var gate = props.Descendants("CoreVideoLicenceGate").Single().Value.Trim();
        return gate switch
        {
            "on" => "enforced",
            "off" => "dormant",
            _ => throw new InvalidOperationException($"LicenceGate.props sets '{gate}'"),
        };
    }
}
