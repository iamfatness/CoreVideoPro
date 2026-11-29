namespace CoreVideoPro.MediaCore.Services;

/// <summary>The one operator vocabulary for graphics playout (P1 Studio graphics rail). Every
/// button label, section header and note on the Graphics and Studio surfaces comes from here, so
/// the words never drift between pages. Retired words (Play In, To Preview, Play Out, Clear cue,
/// Check Take) must not be added back; control API ids keep their own names.</summary>
public static class GraphicsOperateWords
{
    public const string Cue = "Cue";
    public const string RemoveCue = "Remove cue";
    public const string Show = "Show";
    public const string Hide = "Hide";
    public const string Update = "Update";
    public const string UpdateOnAir = "Update on air";
    public const string ClearAll = "Clear all…";
    public const string ClearAllTitle = "Clear all graphics?";
    public const string ClearAllConfirm = "Clear all";
    public const string Cancel = "Cancel";
    public const string MoveUp = "Move up";
    public const string MoveDown = "Move down";
    public const string RemoveGraphic = "Remove graphic";

    /// <summary>The Clear all confirmation body: what will leave Program, and that cued graphics are untouched.</summary>
    public static string ClearAllBody(int onAir) =>
        $"This hides {(onAir == 1 ? "the graphic" : $"all {onAir} graphics")} on Program now. Cued graphics stay cued.";

    public const string OnAirHeader = "ON AIR";
    public const string ShowGraphicsHeader = "SHOW GRAPHICS";
    public const string ShotLayoutsHeader = "SHOT LAYOUTS";
    public const string EditHeader = "EDIT";

    public const string CueAndTake = "Cue and Take";
    public const string Take = "Take";

    public const string EditsNotOnAir = "edits not on air";
    /// <summary>Update refused (and EDIT's note) when the row's design changed since it went on air: Update swaps text only.</summary>
    public const string DesignChangedShowAgain = "Design changed: Show again to put it on air";

    /// <summary>The note shown when a staged change would replace <paramref name="label"/> (P2 copy).</summary>
    public static string WillReplace(string label) => $"will replace {label}";
}
