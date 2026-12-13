namespace CoreVideoPro.MediaCore.Services;

/// <summary>The one operator vocabulary for graphics playout (P1 Studio graphics rail). Every
/// button label, section header and note on the Graphics and Studio surfaces comes from here, so
/// the words never drift between pages. Retired words (Play In, To Preview, Play Out, Clear cue,
/// Check Take) must not be added back; control API ids keep their own names.</summary>
public static class GraphicsOperateWords
{
    /// <summary>P4 ruling 8: a Shot Layout holding a Lower third row and Tile names while "Lower third hides tile names" is on.</summary>
    public const string LayoutLowerThirdWithTileNames = "This layout puts a lower third and tile names up together while 'Lower third hides tile names' is on. Remove one, or turn that off.";
    // ---- P4 Task 9: Tile names (smart tile names) --------------------------------------------------------------------
    /// <summary>The grouped ON AIR pill: "Names · 4" (one plate per person that is drawn). Short so the name never truncates beside the key preview.</summary>
    public static string TileNamesPeople(int drawn) => $"Names · {drawn}";
    /// <summary>The grouped chip while the group is up but nothing is drawn (nobody on screen to name: no multi-up tile and no solo shot of a
    /// named person): armed, never on air.</summary>
    public const string TileNamesArmed = "Tile names · armed";
    public const string TileNamesWaiting = "Participant names are enabled. No name plates are showing on Program.";
    public static string SmallTiles(int count) => count == 1 ? "1 tile too small" : $"{count} tiles too small";
    public const string OriginSources = "from Sources", OriginZoom = "from Zoom", OriginMukana = "from Mukana";
    public const string TileTooSmall = "tile too small", NotInThisScene = "not in this scene", NoName = "no name";
    /// <summary>Solo names ruling S7: a Lower third bound to this person is on Program while "Lower third hides tile names" is off, so the
    /// core draws no plate for them (no double names).</summary>
    public const string NamedByLowerThird = "named by a lower third";
    /// <summary>Solo names ruling S10: the plate steps aside for a lower third that names this person or covers a solo plate's spot.</summary>
    public static string StepsAsideFor(string graphic) => $"steps aside for {graphic}";
    public const string FixName = "Fix name…", ShowTileName = "Show tile name", HideTileName = "Hide tile name";
    /// <summary>The Source menu's entry (it also names what the fix is for) and the reason it is disabled without a Tile names row.</summary>
    public const string FixNameForTileNames = "Fix name (for tile names)…";
    public const string NoTileNamesRow = "No Tile names row";
    public const string ChooseTileNameStyle = "Choose a tile name style";
    /// <summary>Ruling 12: best effort, once per session, on a successful Tile names Show while Program routes a Zoom window capture.</summary>
    public const string BurnedInZoomNames = "This scene shows a Zoom window. If it shows Zoom's own names, turn them off in Zoom so names don't show twice.";

    public const string Cue = "Cue";
    public const string RemoveCue = "Remove cue";
    public const string Show = "Show";
    public const string Hide = "Hide";
    public const string Update = "Update";
    public const string UpdateOnAir = "Update on air";
    public const string ClearAll = "Hide all…";
    public const string ClearAllTitle = "Hide all graphics?";
    public const string ClearAllConfirm = "Hide all";
    public const string Cancel = "Cancel";
    public const string MoveUp = "Move up";
    public const string MoveDown = "Move down";
    public const string RemoveGraphic = "Remove graphic";

    /// <summary>The Hide all (formerly Clear all) confirmation body: what will leave Program, and that cued graphics are untouched.</summary>
    public static string ClearAllBody(int onAir) =>
        $"This hides {(onAir == 1 ? "the graphic" : $"all {onAir} graphics")} on Program now. Cued graphics stay cued.";

    public const string OnAirHeader = "ON AIR";
    public const string ShowGraphicsHeader = "SHOW GRAPHICS";
    public const string ForThisShotHeader = "FOR THIS SHOT";
    public const string ShowHeader = "SHOW";
    public const string BrandingHeader = "BRANDING";
    public const string DataHeader = "DATA";
    public const string ShotLayoutsHeader = "SHOT LAYOUTS";
    public const string EditHeader = "EDIT";

    public const string CueAndTake = "Cue and Take";
    public const string Take = "Take";

    public const string EditsNotOnAir = "edits not on air";
    /// <summary>Update refused (and EDIT's note) when the row's design changed since it went on air: Update swaps text only.</summary>
    public const string DesignChangedShowAgain = "Design changed: Show again to put it on air";
    /// <summary>Tile names on air after a new look, place, size or motion (P1/P5 contract: a design change needs a Show, with its entrance).
    /// Colours and names still go out on Update.</summary>
    public const string TileNamesLookShowAgain = "New tile names look: Hide the tile names and Show them again to put it on air";
    /// <summary>Review fix round 2 (ruling): a title gained by a person whose drawn plate is the compact one appears at the next Show. Update
    /// never swaps the plate (a swap replays the entrance in a still scene), so the person's line and the row say it until then.</summary>
    public const string TitleWaitsForShow = "new title appears at the next Show (compact plate)";
    public static string TitlesWaitingNote(IReadOnlyList<string> names) => "New title waits for the next Show: " + string.Join(", ", names);
    public static string TitleWaitsUpdateNote(string name) => $"{name}'s new title appears the next time Tile names are shown (their plate is compact).";

    /// <summary>The note shown when a staged change would replace <paramref name="label"/> (P2 copy).</summary>
    public static string WillReplace(string label) => $"will replace {label}";
    /// <summary>The note when a Show would suspend <paramref name="label"/> until it ends (a Full screen over a Lower third).</summary>
    public static string WillHide(string label) => $"hides {label} until it ends";
    /// <summary>The note when a Show would present under an on-air Full screen <paramref name="label"/>.</summary>
    public static string StaysHiddenUnder(string label) => $"stays hidden under {label}";
    /// <summary>A held chip: suspended under <paramref name="label"/>.</summary>
    public static string HiddenUnder(string label) => $"hidden under {label}";
    /// <summary>A held chip: waiting for <paramref name="label"/>'s exit to finish.</summary>
    public static string WaitingFor(string label) => $"waiting for {label} to leave";
    public const string StackInstead = "Stack instead";
    /// <summary>A held chip's air clock (shell-observed): shown instead of time on air.</summary>
    public const string Held = "held";
    /// <summary>Manage show settings (P2): the replace-timing picker's label and choices, and the Lower third / Tile names switch.</summary>
    public const string WhenReplacing = "When replacing";
    public static string ReplaceTimingLabel(string timing) => timing == Models.GraphicsSlots.Wait ? "Wait for exit" : "Overlap (wipe through)";
    public const string LowerThirdHidesTileNames = "Lower third hides tile names";
    /// <summary>The Manage slot column's label for a row that never claims a slot (a Web page or the Caption row).</summary>
    public const string SlotFreeFixed = "Free";
    /// <summary>The slot picker's automatic choice, naming the family default it resolves to.</summary>
    public static string Automatic(string slotLabel) => $"Automatic ({slotLabel})";

    // ---- scene ties (P3) ---------------------------------------------------------------------
    /// <summary>A held chip whose hold is the core's scene hold ("@scene"): the graphic is excepted from the scene Program is in.</summary>
    public const string HiddenInThisScene = "hidden in this scene";
    /// <summary>A row note: an operator Hide holds a tied graphic down until Program next enters one of its scenes.</summary>
    public const string HiddenUntilNextCut = "hidden until the next cut into its scenes";
    /// <summary>A Preview chip for a tied graphic the next cut will bring: "with Interview".</summary>
    public static string WithScene(string scene) => $"with {scene}";
    /// <summary>The core's graphics instance cap (native <c>kMaxGraphicsInstances</c>, GraphicsInstances.h; 32 since P4).
    /// The shell never enforces it: the core answers <c>instance-capacity</c>. Only the operator words quote it.</summary>
    public const int CoreGraphicsCapacity = 32;
    /// <summary>The lasting note of a tied row the core could not arm because it holds <see cref="CoreGraphicsCapacity"/> graphics.</summary>
    public const string NotArmed = "Not armed: the core holds 32 graphics. Remove one or untie a row.";
    /// <summary>Programme final review I3: a Cue or Show the core refused for its <see cref="CoreGraphicsCapacity"/>-graphic cap after the
    /// shell released every idle row graphic it could. Never the raw core code.</summary>
    public const string CapacityFull = "The show already has 32 graphics loaded. Hide or remove one, then try again.";
    /// <summary>The core's capacity code (<c>instance-capacity</c>) as operator words (<see cref="CapacityFull"/>); any other reason unchanged.</summary>
    public static string ForOperator(string reason) => IsCapacityCode(reason) ? CapacityFull : reason;
    /// <summary>True for the core's capacity refusal, raw (<c>instance-capacity</c>) or already in <see cref="CapacityFull"/> words.</summary>
    public static bool IsCapacityCode(string reason) => reason.Contains("instance-capacity", StringComparison.Ordinal) || reason == CapacityFull;
    public const string Scenes = "Scenes";
    public const string AllScenes = "All scenes";
    public const string OnlyIn = "Only in";
    public const string AllExcept = "All except";
    public const string TieToScene = "Tie to scene";
    public const string TiedToThisScene = "Graphics tied to this scene";
    public const string NoneTied = "None tied";
}
