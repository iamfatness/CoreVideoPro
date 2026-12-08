using System.Text.Json;
using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>A question's location as a country flag asset id (OH2 pack, Plan 2; spec 6.3). Pure and table-driven: the shell writes the id into
/// the question's <see cref="FlagField"/>, and a template that ships the matching <c>flag-xx</c> asset draws it. The rule fixes OH2's US-state
/// bug (a trailing state code after a comma is the US flag, never Canada, Germany or India). Lookups are case-insensitive and each token is
/// trimmed of a trailing <c>.</c> and whitespace. First match wins:
/// <list type="number">
/// <item>the text after the last comma is a 2-letter code: a US state, DC or territory gives <c>us</c>, else a Canadian province or territory
/// gives <c>ca</c>, else a shipped alpha-2 code gives that code;</item>
/// <item>the text after the last comma (the whole location when it has no comma), as a whole, is a US state / DC / Puerto Rico or Canadian
/// province / territory full name (checked first), else a country name, alpha-3 code or alias;</item>
/// <item>the last space-separated token of the whole location is a shipped alpha-2 code, else a US state or territory code (<c>Austin TX</c>),
/// else a US state or Canadian province name as the last two words or the last word (<c>Atlanta Georgia</c>, <c>Halifax Nova Scotia</c>),
/// else an alpha-3 code or a one-word name or alias (OH2's own rule, e.g. <c>Washington, D.C. USA</c>);</item>
/// <item>otherwise no flag (<c>""</c>): the template's flag layer collapses.</item>
/// </list>
/// Known and accepted: <c>Berlin, DE</c> is the US flag (DE is Delaware); <c>Tbilisi, Georgia</c> and <c>San Juan, Puerto Rico</c> are the US flag.</summary>
public static class GraphicsQuestionFlags
{
    /// <summary>The question field that carries the flag asset id.</summary>
    public const string FlagField = "flag";
    private const string AssetPrefix = "flag-";

    /// <summary>The shipped set (code, ISO alpha-3, English short name), in the pack's order. The oh2 pack ships one <c>flag-xx</c> PNG per
    /// row, under the engine's 127-asset cap per template; any other country gets no flag.</summary>
    private static readonly (string Code, string Alpha3, string Name)[] Shipped = [
        ("us", "USA", "United States"), ("ca", "CAN", "Canada"), ("mx", "MEX", "Mexico"), ("gt", "GTM", "Guatemala"), ("bz", "BLZ", "Belize"),
        ("sv", "SLV", "El Salvador"), ("hn", "HND", "Honduras"), ("ni", "NIC", "Nicaragua"), ("cr", "CRI", "Costa Rica"), ("pa", "PAN", "Panama"),
        ("cu", "CUB", "Cuba"), ("jm", "JAM", "Jamaica"), ("ht", "HTI", "Haiti"), ("do", "DOM", "Dominican Republic"), ("bs", "BHS", "Bahamas"),
        ("bb", "BRB", "Barbados"), ("tt", "TTO", "Trinidad and Tobago"), ("ag", "ATG", "Antigua and Barbuda"), ("dm", "DMA", "Dominica"),
        ("gd", "GRD", "Grenada"), ("kn", "KNA", "Saint Kitts and Nevis"), ("lc", "LCA", "Saint Lucia"), ("vc", "VCT", "Saint Vincent and the Grenadines"),
        ("co", "COL", "Colombia"), ("ve", "VEN", "Venezuela"), ("ec", "ECU", "Ecuador"), ("pe", "PER", "Peru"), ("bo", "BOL", "Bolivia"),
        ("br", "BRA", "Brazil"), ("py", "PRY", "Paraguay"), ("uy", "URY", "Uruguay"), ("ar", "ARG", "Argentina"), ("cl", "CHL", "Chile"),
        ("gy", "GUY", "Guyana"), ("sr", "SUR", "Suriname"), ("pr", "PRI", "Puerto Rico"), ("gb", "GBR", "United Kingdom"), ("ie", "IRL", "Ireland"),
        ("fr", "FRA", "France"), ("de", "DEU", "Germany"), ("nl", "NLD", "Netherlands"), ("be", "BEL", "Belgium"), ("lu", "LUX", "Luxembourg"),
        ("ch", "CHE", "Switzerland"), ("at", "AUT", "Austria"), ("it", "ITA", "Italy"), ("es", "ESP", "Spain"), ("pt", "PRT", "Portugal"),
        ("dk", "DNK", "Denmark"), ("no", "NOR", "Norway"), ("se", "SWE", "Sweden"), ("fi", "FIN", "Finland"), ("is", "ISL", "Iceland"),
        ("ee", "EST", "Estonia"), ("lv", "LVA", "Latvia"), ("lt", "LTU", "Lithuania"), ("pl", "POL", "Poland"), ("cz", "CZE", "Czechia"),
        ("sk", "SVK", "Slovakia"), ("hu", "HUN", "Hungary"), ("si", "SVN", "Slovenia"), ("hr", "HRV", "Croatia"), ("ba", "BIH", "Bosnia and Herzegovina"),
        ("rs", "SRB", "Serbia"), ("me", "MNE", "Montenegro"), ("mk", "MKD", "North Macedonia"), ("al", "ALB", "Albania"), ("gr", "GRC", "Greece"),
        ("bg", "BGR", "Bulgaria"), ("ro", "ROU", "Romania"), ("md", "MDA", "Moldova"), ("ua", "UKR", "Ukraine"), ("by", "BLR", "Belarus"),
        ("ru", "RUS", "Russia"), ("mt", "MLT", "Malta"), ("cy", "CYP", "Cyprus"), ("li", "LIE", "Liechtenstein"), ("mc", "MCO", "Monaco"),
        ("sm", "SMR", "San Marino"), ("ad", "AND", "Andorra"), ("va", "VAT", "Vatican City"), ("au", "AUS", "Australia"), ("nz", "NZL", "New Zealand"),
        ("fj", "FJI", "Fiji"), ("pg", "PNG", "Papua New Guinea"), ("cn", "CHN", "China"), ("jp", "JPN", "Japan"), ("kr", "KOR", "South Korea"),
        ("in", "IND", "India"), ("pk", "PAK", "Pakistan"), ("bd", "BGD", "Bangladesh"), ("id", "IDN", "Indonesia"), ("ph", "PHL", "Philippines"),
        ("vn", "VNM", "Vietnam"), ("th", "THA", "Thailand"), ("my", "MYS", "Malaysia"), ("sg", "SGP", "Singapore"), ("tw", "TWN", "Taiwan"),
        ("hk", "HKG", "Hong Kong"), ("il", "ISR", "Israel"), ("tr", "TUR", "Turkey"), ("sa", "SAU", "Saudi Arabia"), ("ae", "ARE", "United Arab Emirates"),
        ("qa", "QAT", "Qatar"), ("kw", "KWT", "Kuwait"), ("ir", "IRN", "Iran"), ("iq", "IRQ", "Iraq"), ("lk", "LKA", "Sri Lanka"),
        ("np", "NPL", "Nepal"), ("kz", "KAZ", "Kazakhstan"), ("ng", "NGA", "Nigeria"), ("za", "ZAF", "South Africa"), ("eg", "EGY", "Egypt"),
        ("ke", "KEN", "Kenya"), ("gh", "GHA", "Ghana"), ("et", "ETH", "Ethiopia"), ("ma", "MAR", "Morocco"), ("dz", "DZA", "Algeria"),
        ("tn", "TUN", "Tunisia"), ("tz", "TZA", "Tanzania"), ("ug", "UGA", "Uganda"), ("zw", "ZWE", "Zimbabwe"), ("ge", "GEO", "Georgia"),
        ("am", "ARM", "Armenia"), ("az", "AZE", "Azerbaijan"),
    ];

    /// <summary>Aliases beyond the English short names and alpha-3 codes (spec 6.3). Diacritic aliases are listed with and without their marks;
    /// input is never normalised otherwise.</summary>
    private static readonly (string Alias, string Code)[] Aliases = [
        ("usa", "us"), ("u.s.a.", "us"), ("u.s.", "us"), ("united states", "us"), ("united states of america", "us"), ("america", "us"),
        ("uk", "gb"), ("u.k.", "gb"), ("great britain", "gb"), ("britain", "gb"), ("england", "gb"), ("scotland", "gb"), ("wales", "gb"), ("northern ireland", "gb"),
        ("holland", "nl"), ("the netherlands", "nl"),
        ("deutschland", "de"),
        ("korea", "kr"), ("south korea", "kr"),
        ("czechia", "cz"), ("czech republic", "cz"),
        ("uae", "ae"),
        ("brasil", "br"),
        ("méxico", "mx"), ("mexico", "mx"),
        ("españa", "es"), ("espana", "es"),
        ("türkiye", "tr"), ("turkiye", "tr"),
        ("viet nam", "vn"),
        ("d.c.", "us"), // final fix wave M1: "Washington, D.C."
    ];

    private static readonly HashSet<string> UsCodes = new([
        "AL", "AK", "AZ", "AR", "CA", "CO", "CT", "DE", "FL", "GA", "HI", "ID", "IL", "IN", "IA", "KS", "KY", "LA", "ME", "MD", "MA", "MI", "MN", "MS",
        "MO", "MT", "NE", "NV", "NH", "NJ", "NM", "NY", "NC", "ND", "OH", "OK", "OR", "PA", "RI", "SC", "SD", "TN", "TX", "UT", "VT", "VA", "WA", "WV",
        "WI", "WY", "DC", "PR", "GU", "VI", "AS", "MP"], StringComparer.OrdinalIgnoreCase);
    private static readonly HashSet<string> CanadaCodes = new(["AB", "BC", "MB", "NB", "NL", "NS", "NT", "NU", "ON", "PE", "QC", "SK", "YT"], StringComparer.OrdinalIgnoreCase);

    /// <summary>US state, DC and Puerto Rico full names, and Canadian province and territory full names (controller ruling 2026-12-08):
    /// rule 2 checks these before country names, so <c>Atlanta, Georgia</c> is the US flag (the OH audience is mostly American) and
    /// <c>Halifax, Nova Scotia</c> is Canada's.</summary>
    private static readonly Dictionary<string, string> RegionByName = BuildRegions();

    private static Dictionary<string, string> BuildRegions()
    {
        string[] us = [
            "Alabama", "Alaska", "Arizona", "Arkansas", "California", "Colorado", "Connecticut", "Delaware", "Florida", "Georgia", "Hawaii", "Idaho",
            "Illinois", "Indiana", "Iowa", "Kansas", "Kentucky", "Louisiana", "Maine", "Maryland", "Massachusetts", "Michigan", "Minnesota",
            "Mississippi", "Missouri", "Montana", "Nebraska", "Nevada", "New Hampshire", "New Jersey", "New Mexico", "New York", "North Carolina",
            "North Dakota", "Ohio", "Oklahoma", "Oregon", "Pennsylvania", "Rhode Island", "South Carolina", "South Dakota", "Tennessee", "Texas",
            "Utah", "Vermont", "Virginia", "Washington", "West Virginia", "Wisconsin", "Wyoming", "District of Columbia", "Puerto Rico"];
        string[] canada = [
            "Alberta", "British Columbia", "Manitoba", "New Brunswick", "Newfoundland and Labrador", "Nova Scotia", "Northwest Territories",
            "Nunavut", "Ontario", "Prince Edward Island", "Quebec", "Québec", "Saskatchewan", "Yukon"];
        var regions = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        foreach (var name in us) regions[name] = "us";
        foreach (var name in canada) regions[name] = "ca";
        return regions;
    }

    private static readonly string[] Codes = Shipped.Select(s => s.Code).ToArray();
    private static readonly HashSet<string> ShippedSet = new(Codes, StringComparer.OrdinalIgnoreCase);
    private static readonly Dictionary<string, string> NamesByCode = Shipped.ToDictionary(s => s.Code, s => s.Name, StringComparer.OrdinalIgnoreCase);
    /// <summary>English names, alpha-3 codes and aliases, keyed by their trimmed form (so <c>u.s.a.</c> matches a trimmed <c>U.S.A</c>).</summary>
    private static readonly Dictionary<string, string> CodeByName = BuildNames();

    private static Dictionary<string, string> BuildNames()
    {
        var names = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        foreach (var (code, alpha3, name) in Shipped) { names[Trim(name)] = code; names[alpha3] = code; }
        foreach (var (alias, code) in Aliases) names[Trim(alias)] = code;
        return names;
    }

    /// <summary>The 125 shipped alpha-2 codes, lowercase, in the pack's order.</summary>
    public static IReadOnlyList<string> ShippedCodes => Codes;

    /// <summary>The asset id for a shipped code: <c>flag-</c> + the code.</summary>
    public static string AssetIdFor(string code) => AssetPrefix + code;

    /// <summary>The English short name of a shipped code, or <c>""</c>.</summary>
    public static string EnglishName(string code) => NamesByCode.GetValueOrDefault(code ?? "", "");

    /// <summary>The flag asset id for a free-text location (<c>flag-xx</c>), or <c>""</c> when no shipped country matches.</summary>
    public static string AssetId(string? location) => Code(location) is { Length: > 0 } code ? AssetIdFor(code) : "";

    private static string Code(string? location)
    {
        var text = Trim(location ?? "");
        if (text.Length == 0) return "";
        var comma = text.LastIndexOf(',');
        var tail = comma < 0 ? text : Trim(text[(comma + 1)..]);
        // 1. a 2-letter code after the last comma: US state / territory, then Canadian province, then a shipped code.
        if (comma >= 0 && tail.Length == 2)
        {
            if (UsCodes.Contains(tail)) return "us";
            if (CanadaCodes.Contains(tail)) return "ca";
            if (ShippedSet.Contains(tail)) return tail.ToLowerInvariant();
        }
        // 2. the text after the last comma, as a whole, is a US state or Canadian province name (before countries), else a country name,
        // alpha-3 code or alias.
        if (tail.Length > 0 && RegionByName.TryGetValue(tail, out var region)) return region;
        if (tail.Length > 0 && CodeByName.TryGetValue(tail, out var named)) return named;
        // 3. the last space-separated token of the whole location (OH2's rule).
        var space = text.LastIndexOfAny([' ', '\t', ',']);
        var token = Trim(space < 0 ? text : text[(space + 1)..]);
        if (token.Length == 2 && ShippedSet.Contains(token)) return token.ToLowerInvariant();
        // A US state or territory code that is not also a shipped ISO code is the US (ruling 2026-12-08: "Austin TX"); "Austin CA" stays Canada.
        if (token.Length == 2 && UsCodes.Contains(token)) return "us";
        // A state or province name as the last two words, then the last word, before country names (final fix wave M2: "Atlanta Georgia",
        // "Halifax Nova Scotia"); longer names (District of Columbia, Prince Edward Island) need the comma form.
        var words = text.Split([' ', '\t', ','], StringSplitOptions.RemoveEmptyEntries).Select(Trim).Where(w => w.Length > 0).ToArray();
        if (words.Length >= 3 && RegionByName.TryGetValue(words[^2] + " " + words[^1], out var twoWords)) return twoWords;
        if (words.Length >= 2 && RegionByName.TryGetValue(token, out var oneWord)) return oneWord;
        return token.Length > 0 && CodeByName.TryGetValue(token, out var tokenCode) ? tokenCode : "";
    }

    private static string Trim(string token) => token.Trim().TrimEnd('.').Trim();

    /// <summary>Every key <see cref="GraphicsPlayoutService.QuestionFields(string, string, string, string)"/> writes.</summary>
    internal static readonly IReadOnlyList<string> QuestionKeys = [.. GraphicsPlayoutService.QuestionFields("", "").Keys];

    /// <summary>The last step for the fields sent for a row on an installed template (Show, Cue, Update, Shot Layouts, thumbnails), after
    /// they were filtered to the template:
    /// <list type="number">
    /// <item>a Q&amp;A question row sends "" for every question key the template declares and the row lacks, so a row saved before the
    /// upgrade (or a look changed to oh2 over an older question) never airs the template's sample asker, location or flag (final fix wave C1);</item>
    /// <item>when the template declares a <c>location</c> field and an image field <see cref="FlagField"/>, the flag is recomputed from the
    /// location actually sent (an EDIT box or a Shot Layout override may have changed it; controller ruling, I3);</item>
    /// <item><see cref="BlankUndeclaredFlag"/>.</item>
    /// </list></summary>
    internal static void FinishSentFields(GraphicsPlaylistRow row, Dictionary<string, JsonElement> fields, NativeGraphicsTemplate installed)
    {
        if (installed.Runtime != "declarative") return;
        var declared = installed.Fields;
        if (row.Feed == GraphicsPlaylistRow.QuestionFeed)
            foreach (var key in QuestionKeys)
                if (!fields.ContainsKey(key) && declared.Any(f => f.Id == key)) fields[key] = JsonSerializer.SerializeToElement("");
        if (declared.Any(f => f.Id == FlagField && f.Type == "image") && declared.FirstOrDefault(f => f.Id == GraphicsPlayoutService.LocationField) is { } location)
        {
            var sent = fields.TryGetValue(location.Id, out var value) ? value : location.Default ?? default;
            fields[FlagField] = JsonSerializer.SerializeToElement(AssetId(sent.ValueKind == JsonValueKind.String ? sent.GetString() : ""));
        }
        BlankUndeclaredFlag(fields, installed);
    }

    /// <summary>The undeclared-flag guard (Review Focus 2): when the outgoing fields for an installed template carry a non-empty
    /// <see cref="FlagField"/> that is not an <c>id</c> in the template definition's <c>assets</c> array, the value is replaced with
    /// <c>""</c> so the template collapses the layer instead of failing to draw. Only an image field with the id <c>flag</c> is touched
    /// (a Designer string field that happens to be called <c>flag</c> is left alone, M5); the fields were already filtered to the
    /// template's declared ones, so a template without a <c>flag</c> field never reaches the definition lookup.</summary>
    internal static void BlankUndeclaredFlag(Dictionary<string, JsonElement> fields, NativeGraphicsTemplate installed)
    {
        if (!fields.TryGetValue(FlagField, out var value) || value.ValueKind != JsonValueKind.String || value.GetString() is not { Length: > 0 } id) return;
        if (!installed.Fields.Any(f => f.Id == FlagField && f.Type == "image")) return;
        if (installed.Definition is { ValueKind: JsonValueKind.Object } definition &&
            definition.TryGetProperty("assets", out var assets) && assets.ValueKind == JsonValueKind.Array &&
            assets.EnumerateArray().Any(asset => asset.ValueKind == JsonValueKind.Object && asset.TryGetProperty("id", out var assetId) &&
                assetId.ValueKind == JsonValueKind.String && assetId.GetString() == id))
            return;
        fields[FlagField] = JsonSerializer.SerializeToElement("");
    }
}
