using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Tests;

/// <summary>Catalog entries shaped exactly as the real media core publishes them (<c>GraphicsTemplateRegistry::publishLocked</c>), so tests
/// cannot be friendlier than the wire (P5 final review C2):
/// <list type="bullet">
/// <item>compatibility presets: <c>runtime: "compatibility"</c>, no <c>definition</c>, no <c>builtIn</c>, no <c>pack</c>;</item>
/// <item>curated looks: declarative with a <c>definition</c> and an empty package root, no <c>builtIn</c>, no <c>pack</c>;</item>
/// <item>style pack templates: declarative with a <c>definition</c>, <c>pack</c> and <c>builtIn: true</c>.</item>
/// </list></summary>
internal static class GraphicsWireCatalog
{
    public const string LogoSha = "5c998247459cadf4c7229c685d5ca8257e92e1154a19767a4be874c69def0d09";

    private static string Hash(string id) =>
        Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(System.Text.Encoding.UTF8.GetBytes(id))).ToLowerInvariant();

    public static NativeGraphicsTemplate Compatibility(string id) => new()
    {
        TemplateId = id, TemplateVersion = 1, Name = id, Family = "lower-third", Runtime = "compatibility",
    };

    public static NativeGraphicsTemplate Curated(string id, string family = "title", bool logo = false)
    {
        var definition = logo
            ? $$"""{"schemaVersion":1,"templateId":"{{id}}","templateVersion":1,"name":"{{id}}","family":"{{family}}","layers":[],"assets":[{"id":"logo","file":"assets/{{LogoSha}}.png","sha256":"{{LogoSha}}"}]}"""
            : $$$"""{"schemaVersion":1,"templateId":"{{{id}}}","templateVersion":1,"name":"{{{id}}}","family":"{{{family}}}","layers":[{"type":"text","font":{"token":"brand.fontBody"}}]}""";
        return new()
        {
            SchemaVersion = 1, TemplateId = id, TemplateVersion = 1, Name = id, Family = family, Runtime = "declarative", ManifestHash = Hash(id),
            Definition = JsonDocument.Parse(definition).RootElement.Clone(),
            Fields = [new() { Id = "heading", Type = "string", Default = JsonSerializer.SerializeToElement("") }, new() { Id = "subtitle", Type = "string", Default = JsonSerializer.SerializeToElement("") }],
        };
    }

    public static NativeGraphicsTemplate Pack(string id, string packId, string font = "Barlow Semi Condensed", string family = "lower-third") => new()
    {
        SchemaVersion = 1, TemplateId = id, TemplateVersion = 1, Name = id, Family = family, Runtime = "declarative", ManifestHash = Hash(id),
        BuiltIn = true, Pack = new NativeGraphicsTemplatePack { Id = packId, Name = packId, Genre = "news" }, PackageRoot = @"C:\Program Files\CoreVideo Pro\graphics-packs\" + packId,
        Definition = JsonDocument.Parse($$"""{"schemaVersion":1,"templateId":"{{id}}","templateVersion":1,"layers":[{"type":"text","font":"{{font}}"}]}""").RootElement.Clone(),
        Fields = [new() { Id = "heading", Type = "string", Default = JsonSerializer.SerializeToElement("") }],
    };

    /// <summary>What a real core lists with no packs installed: the three compatibility presets and the six curated looks.</summary>
    public static IReadOnlyList<NativeGraphicsTemplate> Core() =>
    [
        Compatibility("compact-solid"), Compatibility("minimal-accent"), Compatibility("broadcast"),
        Curated("corporate-lower-third", "lower-third"), Curated("logo-accent", "lower-third"), Curated("transparent-name", "lower-third"),
        Curated("centered-title"), Curated("corner-logo", "bug", logo: true), Curated("clock-panel", "clock"),
    ];
}
