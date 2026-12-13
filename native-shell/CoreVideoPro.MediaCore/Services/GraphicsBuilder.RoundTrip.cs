using CoreVideoPro.MediaCore.Models;

namespace CoreVideoPro.MediaCore.Services;

/// <summary>Edit round trip (2026-11-30): what an edit in the builder or a design re-pin must keep on the row it saves over, beyond what
/// <see cref="GraphicsBuilder.RowFrom"/> rebuilds from the form. Pinned by <c>GraphicsEditRoundTripTests</c> for every row kind.</summary>
public static partial class GraphicsBuilder
{
    /// <summary>The bindings the form does not show: a Q&amp;A question or Headline row keeps its persisted feed id (without it the
    /// <c>ohg.gfx.*</c> actions and the Mukana questions find no row) and the Q&amp;A row its local question queue (Task 8.3), and a data table row keeps its data binding while it stays on the same template (a
    /// re-pin to a newer design version re-reads the binding from the design: <see cref="GraphicsDesignWorkflow.PlaylistRow(GraphicsDesign, NativeGraphicsTemplate, NativeGraphicsDraft, IReadOnlyList{GraphicsPlaylistRow}, GraphicsPlaylistRow?)"/>).
    /// Each is kept only where the row can still carry it (a Title without a names list or Sources following), so a save never fails on it.</summary>
    internal static GraphicsPlaylistRow KeepBindings(GraphicsPlaylistRow? existing, NativeGraphicsTemplate template, GraphicsPlaylistRow edited)
    {
        if (existing is null) return edited;
        var plainTitle = edited.Kind == GraphicsPlaylistRow.Title && !edited.HasVariants && !edited.FollowSources;
        var feed = existing.Feed is { } kept && plainTitle ? kept : edited.Feed;
        return edited with {
            Feed = feed,
            // Task 8.3: the Q&A row's local question queue stays with its feed.
            Questions = feed == GraphicsPlaylistRow.QuestionFeed ? existing.Questions ?? edited.Questions : null,
            DataBinding = existing.DataBinding is { } data && plainTitle && existing.TemplateId == template.TemplateId && existing.TemplateVersion == template.TemplateVersion ? data : edited.DataBinding,
        };
    }

    /// <summary>Why the builder shows no names list and no "Names from Sources" for <paramref name="row"/>: a Q&amp;A question row's text
    /// comes from its question feed, and a Headline row's text is typed by the operator (<see cref="KeepBindings"/> keeps the feed id, so the
    /// two controls would be ignored). Null for every other row.</summary>
    public static string? FeedNote(GraphicsPlaylistRow? row) => row?.Feed switch {
        null => null,
        GraphicsPlaylistRow.HeadlineFeed => "The Headline row's text is typed here, so it has no names list and does not follow Sources.",
        var feed => $"This graphic's text comes from the {(feed == GraphicsPlaylistRow.QuestionFeed ? "Q&A question" : feed)} feed, so it has no names list and does not follow Sources.",
    };

    /// <summary>True when the builder offers the names list and "Names from Sources" for this kind and edited row (null = a new graphic):
    /// a lower third that is neither the Tile names editor nor a feed row.</summary>
    public static bool OffersNamesAndSources(GraphicsBuilderKind kind, GraphicsPlaylistRow? editing) =>
        kind.Family == "lower-third" && kind.RowKind != GraphicsPlaylistRow.TileNames && editing?.Kind != GraphicsPlaylistRow.TileNames && FeedNote(editing) is null;

    /// <summary>Manage's Names list… save (offered on a Guest row and on a names-list row): a list makes the row a names-list Title; an
    /// emptied list puts a row that follows Sources back to a Guest row.</summary>
    public static GraphicsPlaylistRow WithNamesList(GraphicsPlaylistRow current, IReadOnlyList<GraphicsPlaylistVariant> variants) => current with {
        Variants = variants,
        Kind = variants.Count > 0 ? GraphicsPlaylistRow.Title : current.FollowSources ? GraphicsPlaylistRow.Guest : current.Kind };

    /// <summary>The Sponsor card shelf's save: the image is the graphic, so only the name, hotkey, timing and motion come from the form;
    /// an existing row keeps everything else (its image, slot, ties). A new card is a Sponsor placeholder until its image is assigned.</summary>
    public static GraphicsPlaylistRow SponsorRow(IReadOnlyList<GraphicsPlaylistRow> rows, GraphicsPlaylistRow? existing, string name, string hotkey, int playOutAfterMs, NativeGraphicsAnimations? motion)
    {
        var trimmed = name.Trim().Length > 0 ? name.Trim() : "Sponsor card";
        if (trimmed.Length > 128) trimmed = trimmed[..128];
        return (existing ?? new GraphicsPlaylistRow { Id = NewRowId(trimmed, rows), Kind = GraphicsPlaylistRow.Sponsor }) with {
            Name = trimmed, Hotkey = GraphicsPlaylistRow.ValidHotkey(hotkey) ? hotkey : "",
            PlayOutAfterMs = GraphicsPlaylistRow.PlayOutAfterChoices.Contains(playOutAfterMs) ? playOutAfterMs : 0, Motion = motion };
    }
}
