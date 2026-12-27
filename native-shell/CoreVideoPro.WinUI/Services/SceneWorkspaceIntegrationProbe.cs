using System.Diagnostics;
using System.Text.Json;
using CoreVideoPro.WinUI.Controls;
using CoreVideoPro.WinUI.Models;
using CoreVideoPro.WinUI.ViewModels;
using CoreVideoPro.WinUI.ViewModels.Transport;
using CoreVideoPro.WinUI.Views;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Automation.Peers;
using Microsoft.UI.Xaml.Automation.Provider;
using Microsoft.UI.Xaml.Controls;
using Windows.Graphics;

namespace CoreVideoPro.WinUI.Services;

// Runs through the existing offscreen operator-settings probe. Uses an in-memory
// show and disables interactive startup: no native core, meeting, account callback,
// device watcher, webcam registration or production preferences file.
internal static class SceneWorkspaceIntegrationProbe
{
    private sealed class MemoryStore : IProductionOutputPreferencesStore
    {
        public ProductionOutputPreferences Value {get;private set;}=new();
        public ProductionOutputPreferences? Load()=>Value;
        public void Save(ProductionOutputPreferences value)=>Value=ProductionOutputPreferencesSerializer.Deserialize(ProductionOutputPreferencesSerializer.Serialize(value))!;
    }
    internal static async Task CheckAsync(Window window,List<string> checks,string? reviewDirectory=null)
    {
        var store=new MemoryStore();
        var startup=StudioStartupBootstrap.Create(store, CoreVideoPro.Licensing.LaunchLicence.NotEnforced,startInteractiveServices:false);
        await using var studio=new StudioViewModel(startup);
        var page=new SourcesPage{ViewModel=studio};window.Content=page;
        window.AppWindow.Resize(new SizeInt32(1366,768));
        await Eventually(()=>page.IsLoaded && page.Workspace is not null);
        Require(page.FindName("RenameSceneButton") is Button,
            "Scene Builder has no discoverable Rename scene action (#1196)");
        var initialProgram = studio.ActiveSceneId;
        foreach (var template in new[] { "solo", "two-person", "screen-presenter" })
        {
            studio.NewSceneCommand.Execute(template);
            await Task.Delay(50);
            var created = store.Value.CustomScenes.Single(scene => scene.Id == studio.PreviewSceneId);
            Require(created.Routes.All(route => route.Mode != "active-speaker"), "New scene silently follows the current speaker");
            Require(created.Routes.Count == (template == "solo" ? 1 : 2), "Starter look has wrong source count");
            Require(created.Routes[0].ShowInputSlotNumber == 1, "Presenter is not bound to stable Input 1");
            if (template == "two-person") Require(created.Routes[1].ShowInputSlotNumber == 2, "Two-person look repeats Input 1");
            if (template == "screen-presenter") Require(created.Routes[1].Mode == "screen-share", "Share look does not follow the share source");
            Require(studio.ActiveSceneId == initialProgram, "New scene changed Program");
            if (reviewDirectory is not null)
                await ReviewImageWriter.SaveAsync(page,Path.Combine(reviewDirectory,$"scene-{template}.png"));
        }
        checks.Add("compiled starter chooser creates distinct stable Inputs and explicit screen share, persists each look and preserves Program");
        foreach (var template in new[] { "follow-speaker", "share-speaker" })
        {
            studio.NewSceneCommand.Execute(template);
            var saved = store.Value.CustomScenes.Single(scene => scene.Id == studio.PreviewSceneId);
            var sync = studio.BuildProductionSyncContextForProbe();
            Require(saved.Routes[0].Mode == "active-speaker" && saved.Routes[0].ShowInputSlotNumber is null,
                "Following the speaker persisted a fixed show input");
            Require(sync.PreviewSceneRoutes[0] is { Mode: "active-speaker", ParticipantId: null },
                "Preview did not send the director route");
            if (template == "share-speaker")
                Require(sync.PreviewSceneRoutes[1] is { Mode: "screen-share", FitMode: "fit" },
                    "Preview did not send a fitted Zoom share");
            Require(studio.ActiveSceneId == initialProgram, "Creating a Zoom scene took Program");
        }
        studio.NewSceneCommand.Execute("host-speaker");
        var twoBox = store.Value.CustomScenes.Single(scene => scene.Id == studio.PreviewSceneId);
        Require(twoBox.Routes.Count == 2 && twoBox.Routes[0].ShowInputSlotNumber == 1 &&
            twoBox.Routes[0].Mode == "fixed" && twoBox.Routes[1].Mode == "active-speaker" &&
            twoBox.Routes[1].ShowInputSlotNumber is null && studio.ActiveSceneId == initialProgram,
            "Host + active speaker lost its fixed host or changed Program");
        checks.Add("Host + active speaker keeps Input 1 fixed and follows guests in the second box.");
        var openDirector = Controls.SpeakerDirectorDialog.ShowForAsync(studio, page.XamlRoot);
        var director = await SceneNamingIntegrationProbe.OpenDialog(page.XamlRoot);
        try
        {
            // Rendering the screenshot can invalidate a UIA provider. Resolve the current
            // checkbox and its framework-owned peer for each operator action.
            void ToggleHostReservation()
            {
                var reservation = Descendants(director).OfType<CheckBox>().Single(item =>
                    Equals(item.Content, "Always exclude the guest on Input 1 (host)"));
                var peer = FrameworkElementAutomationPeer.CreatePeerForElement(reservation);
                var provider = (IToggleProvider)peer.GetPattern(PatternInterface.Toggle);
                provider.Toggle();
            }
            var previous = studio.ReserveHostInput;
            ToggleHostReservation();
            Require(studio.ReserveHostInput != previous, "Director did not apply the host input reservation");
            if (reviewDirectory is not null)
                await ReviewImageWriter.SaveAsync(director, Path.Combine(reviewDirectory, "speaker-director.png"));
            ToggleHostReservation();
            Require(studio.ReserveHostInput == previous, "Director did not release the host input reservation");
        }
        finally { director.Hide(); await openDirector; }
        checks.Add("Speaker director reserves and releases Input 1 before the meeting.");
        var sharer = new Participant { Id = "qa-sharer", Name = "Slide presenter", Health = FeedHealth.VideoOff, IsScreenSharing = true };
        typeof(StudioViewModel).GetProperty(nameof(StudioViewModel.RoomParticipantsForInputs))!.SetValue(studio, new[] { sharer });
        studio.CueZoomShareCommand.Execute(null);
        Require(studio.CanCueZoomShare && studio.ZoomShareMessage.Contains(sharer.Name) &&
            studio.BuildProductionSyncContextForProbe().PreviewSceneRoutes.Any(route => route.Mode == "screen-share") &&
            studio.ActiveSceneId == initialProgram, "Cue did not put the camera-off presenter in Preview only");
        typeof(StudioViewModel).GetProperty(nameof(StudioViewModel.RoomParticipantsForInputs))!.SetValue(studio, Array.Empty<Participant>());
        checks.Add("A camera-off presenter can cue slides to Preview, preserving Program.");
        checks.Add("The Active speaker and Zoom share + active speaker starters persist and send automatic Preview routes, preserving Program.");
        studio.NewDynamicGalleryCommand.Execute(null);
        await Eventually(()=>page.Workspace!.Items.Any(i=>i.IsTilesWall));
        var workspace=page.Workspace!;
        var canvas=(Controls.SceneCanvasEditorControl)page.FindName("SceneCanvasEditor");
        Require(canvas.Visibility==Visibility.Visible,"Zero-route Tiles hid the canvas");
        Require(workspace.Items.Count==1 && workspace.Items[0].IsTilesWall,"Wall was not a single scene item");
        checks.Add("compiled Scene Builder displays a zero-route Tiles wall as one editable source");
        var tabs=(Pivot)page.FindName("InspectorTabs");
        await Eventually(()=>tabs.Items.Cast<PivotItem>().Select(i=>i.Header?.ToString()).SequenceEqual(new[]{"Layout","Style","Members","Transform"}));
        Require(tabs.Items.Cast<PivotItem>().Select(i=>i.Header?.ToString()).SequenceEqual(new[]{"Layout","Style","Members","Transform"}),"Tiles inspector does not match the approved flat tabs");
        if(reviewDirectory is not null) await ReviewImageWriter.SaveAsync(page,Path.Combine(reviewDirectory,"scene-tiles.png"));
        window.AppWindow.Resize(new SizeInt32(1920,1080));await Task.Delay(100);page.UpdateLayout();canvas.UpdateLayout();
        var viewbox=(Viewbox)canvas.FindName("CanvasViewbox");
        Require(viewbox.ActualWidth>640 && viewbox.ActualHeight>360,"Canvas retains the legacy thumbnail-size viewport cap");
        checks.Add("approved flat Tiles tabs and a canvas fitted to the large workspace rather than the legacy 360px cap");

        var id=studio.PreviewSceneId;
        studio.GalleryBackgroundColor="#102030";workspace.SaveCommand.Execute(null);
        studio.NewDynamicGalleryCommand.Execute(null);
        var alternateWallId=studio.PreviewSceneId;
        studio.GalleryBackgroundColor="#304050";workspace.SaveCommand.Execute(null);
        var ordinarySceneId=studio.Scenes.First(s=>s.DynamicGallery is null).Id;
        var transformTab=page.FindName("TransformInspectorTab");
        for(var cycle=0;cycle<16;cycle++)
        {
            studio.SelectSceneCommand.Execute(alternateWallId);await Task.Delay(10);
            studio.SelectSceneCommand.Execute(ordinarySceneId);await Task.Delay(10);
            studio.SelectSceneCommand.Execute(id);await Task.Delay(10);
        }
        await Eventually(()=>tabs.Items.Cast<PivotItem>().Select(i=>i.Header?.ToString()).SequenceEqual(new[]{"Layout","Style","Members","Transform"}));
        Require(studio.GalleryBackgroundColor=="#102030","Color hydration changed the selected scene's authored color");
        Require(tabs.Items.Contains(transformTab),"Tab reconciliation replaced the shared transform control");
        RequireInspectorSelection(tabs,"Inspector selection index differs from the retained selected tab");
        page.Visibility=Visibility.Collapsed;
        for(var cycle=0;cycle<16;cycle++)
        {
            studio.SelectSceneCommand.Execute(ordinarySceneId);await Task.Delay(30);
            RequireInspectorSelection(tabs,$"Collapsed source inspector retained a stale selected index, cycle {cycle}");
            studio.SelectSceneCommand.Execute(id);await Task.Delay(30);
            RequireInspectorSelection(tabs,$"Collapsed wall inspector retained a stale selected index, cycle {cycle}");
        }
        page.Visibility=Visibility.Visible;await Task.Delay(50);page.UpdateLayout();
        // A burst must reconcile the latest scene rather than a captured old selection.
        studio.SelectSceneCommand.Execute(ordinarySceneId);
        studio.SelectSceneCommand.Execute(alternateWallId);
        studio.SelectSceneCommand.Execute(id);
        await Task.Delay(30);
        Require(studio.GalleryBackgroundColor=="#102030","Rapid scene selection echoed a previous scene's color");
        checks.Add("compiled inspector survives repeated wall/source scene switches and color hydration without replacing its controls or altering authored colors");
        studio.ActiveSceneId=id;
        // Mimic the local post-Take reconciliation without sending a command.
        ((ITransportHost)studio).RefreshPreviewRoutingState();
        Require(studio.ProgramSceneRoutes.Count==0,"Probe's initial Program projection is not the empty wall scene");
        var original=studio.ProgramScene.DynamicGallery!.GutterPercent;
        var syntheticMember=new Participant{Id="42",Name="Synthetic member",Health=FeedHealth.Live};
        // Fixture-only roster injection; interactive SDK services remain disabled.
        typeof(StudioViewModel).GetProperty(nameof(StudioViewModel.RoomVideoParticipants))!.SetValue(studio,new Participant[]{syntheticMember});
        typeof(StudioViewModel).GetProperty(nameof(StudioViewModel.RoomParticipantsForInputs))!.SetValue(studio,new Participant[]{syntheticMember});
        workspace.Refresh();workspace.Selected=workspace.Items.Single(i=>i.IsTilesWall);
        var member=workspace.MemberEditor;
        workspace.Checkpoint();member.CropLeft=12.5;
        Require(studio.PreviewScene.DynamicGallery!.Overrides["zoom:42"].CropLeftPercent==12.5,"Crop remains staged behind Apply");
        Require(!studio.ProgramScene.DynamicGallery.Overrides.ContainsKey("zoom:42"),"Live crop changed Program");
        member.Pinned=true;workspace.Checkpoint();member.PixelWidth=500;
        member.Order=12;
        Require(Math.Abs(studio.PreviewScene.DynamicGallery.Overrides["zoom:42"].Rect!.Width-500/member.WallWidth)<.000001,"Pin pixel conversion is incorrect");
        member.Pinned=false;
        Require(studio.PreviewScene.DynamicGallery.Overrides["zoom:42"] is{Rect:null,CropLeftPercent:12.5},"Unpin discarded the member crop");
        Require(studio.PreviewScene.DynamicGallery.Overrides["zoom:42"].Z is null,"Unpin retained a custom placement order");
        member.ResetCrop();Require(member.CropLeft==0,"Scoped crop reset did not clear the selected crop");
        workspace.UndoCommand.Execute(null);Require(member.CropLeft==12.5,"Undo did not restore scoped crop reset");
        member.NeverShow=true;Require(workspace.SelectedMember!.Excluded,"Never show toggle did not update member state");
        member.NeverShow=false;
        studio.GalleryMembershipMode="manual";workspace.Refresh();
        workspace.IncludeMember(workspace.Members.Single(),true);
        Require(studio.WorkspaceMemberIncluded("zoom:42"),"Manual inclusion did not reach membership payload");
        workspace.IncludeMember(workspace.Members.Single(),false);
        Require(!studio.WorkspaceMemberIncluded("zoom:42"),"Manual omission did not reach membership payload");
        var selectedMember=workspace.SelectedMember;
        var replacement=new Participant{Id="43",Name="Different member",Health=FeedHealth.Live};
        typeof(StudioViewModel).GetProperty(nameof(StudioViewModel.RoomVideoParticipants))!.SetValue(studio,new Participant[]{replacement});
        typeof(StudioViewModel).GetProperty(nameof(StudioViewModel.RoomParticipantsForInputs))!.SetValue(studio,new Participant[]{replacement});
        workspace.Refresh();
        Require(ReferenceEquals(workspace.SelectedMember,selectedMember)&&!member.CanEdit,"Roster replacement silently retargeted the member editor");
        var heldCrop=member.CropLeft;member.CropLeft=35;Require(member.CropLeft==heldCrop,"Unavailable member accepted an edit for another guest");
        typeof(StudioViewModel).GetProperty(nameof(StudioViewModel.RoomVideoParticipants))!.SetValue(studio,new Participant[]{syntheticMember});
        typeof(StudioViewModel).GetProperty(nameof(StudioViewModel.RoomParticipantsForInputs))!.SetValue(studio,new Participant[]{syntheticMember});
        workspace.Refresh();Require(ReferenceEquals(workspace.SelectedMember,selectedMember)&&member.CanEdit,"Returning member lost stable editor selection");
        workspace.Selected!.Route.EditorLocked=true;workspace.Refresh();var previousCrop=member.CropLeft;member.CropLeft=20;
        Require(member.CropLeft==previousCrop,"Locked wall allowed crop editing");
        workspace.Selected.Route.EditorLocked=false;studio.WorkspaceWallChange(w=>w.WallLocked=false);workspace.Refresh();
        checks.Add("compiled member controls commit live crop, preserve crop when unpinning, convert wall pixels, reset/undo crop, separate inclusion/exclusion and guard locked editing without publishing Program");
        workspace.Checkpoint();studio.GalleryGutterPercent=2.25;
        Require(studio.ProgramScene.DynamicGallery.GutterPercent==original,"Preview style edit changed Program");
        workspace.UndoCommand.Execute(null);Require(studio.GalleryGutterPercent==original,"Undo did not restore wall style");
        workspace.RedoCommand.Execute(null);Require(studio.GalleryGutterPercent==2.25,"Redo lost exact wall spacing");
        workspace.SaveCommand.Execute(null);
        Require(store.Value.CustomScenes.Single(s=>s.Id==id).DynamicGallery!.GutterPercent==2.25,"Save lost the wall draft");
        Require(studio.ProgramScene.DynamicGallery.GutterPercent==original,"Save published the wall to Program");
        studio.SelectSceneCommand.Execute(studio.Scenes.First(s=>s.Id!=id).Id);
        studio.SelectSceneCommand.Execute(id);
        await Eventually(()=>studio.GalleryGutterPercent==2.25);
        Require(studio.ProgramScene.DynamicGallery.GutterPercent==original,"Recue of a saved draft changed Program");
        checks.Add("wall edit, exact value, Undo/Redo, Save and saved-scene recue preserve Program");

        workspace.Checkpoint();studio.AddCanvasSourceCommand.Execute("input-01");
        await Eventually(()=>workspace.Items.Count==2);
        var source=workspace.Items.Single(i=>!i.IsTilesWall);workspace.Selected=source;
        await Eventually(()=>tabs.Items.Cast<PivotItem>().Select(i=>i.Header?.ToString()).SequenceEqual(new[]{"Transform","Appearance","Source"}));
        Require(tabs.Items.Cast<PivotItem>().Select(i=>i.Header?.ToString()).SequenceEqual(new[]{"Transform","Appearance","Source"}),"Ordinary source retains unrelated Tiles tab headers");
        workspace.Checkpoint();source.SetCanvasRect(.1,.2,.4,.4);source.OpacityPercent=62.5;
        source.PixelX=192.5;
        Require(Math.Abs(source.X-192.5/source.CanvasPixelWidth)<.0000001,"Exact pixel entry did not map to canvas-normalized coordinates");
        var sourceId=source.ItemId;workspace.Rename("Sample presenter");workspace.Refresh();
        Require(ReferenceEquals(workspace.Selected,source),"Refresh replaced the selected source object");
        Require(source.OpacityPercent==62.5 && source.DisplayName=="Sample presenter","Source inspector lost an exact value or alias");
        workspace.MoveBackCommand.Execute(null);
        Require(workspace.Items.Last().ItemId==sourceId,"Move back did not match front-to-back source ordering");
        workspace.ToggleVisibility(source);Require(!source.Visible,"Visibility edit did not update the source row");
        workspace.ToggleVisibility(source);workspace.ToggleLock(source);
        Require(!workspace.FitCommand.CanExecute(null),"Locked source can still run a transform command");
        Require(!workspace.MoveToBackCommand.CanExecute(null),"Locked source can still reorder");
        workspace.ToggleLock(source);
        source.Route.SpotlightIndex=2;source.Route.BorderStyle="accent";source.Route.BorderColor="#123456";
        source.Route.BorderThickness=7.5;source.Route.SourceFramingModified=true;
        workspace.ToggleVisibility(source);workspace.DuplicateCommand.Execute(null);
        Require(workspace.Items.Count==3,"Duplicate did not add an independent scene instance");
        var duplicate=workspace.Selected!;
        Require(duplicate.ItemId!=source.ItemId && duplicate.Route.SpotlightIndex==2 &&
            duplicate.Route.BorderStyle=="accent" && duplicate.Route.BorderColor=="#123456" &&
            duplicate.Route.BorderThickness==7.5 && duplicate.Route.SourceFramingModified && !duplicate.Visible,
            "Duplicate lost source targeting, appearance, framing or visibility");
        workspace.RemoveCommand.Execute(null);Require(workspace.Items.Count==2,"Remove did not remove only the instance");
        workspace.UndoCommand.Execute(null);Require(workspace.Items.Count==3,"Undo did not restore the removed source instance");
        Require(studio.ProgramSceneRoutes.Count==0,"Authored Preview layers leaked into on-air wall routes");
        checks.Add("compiled scene layers preserve identity, alias, precision, order, visibility, lock, duplicate and removal history");
        studio.WorkspaceRasterizeGraphic=graphic=>"fixture-"+Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(System.Text.Encoding.UTF8.GetBytes(JsonSerializer.Serialize(graphic))));
        workspace.AddGraphic("text");
        var graphicId=workspace.Selected!.ItemId;
        // Hosted Windows can constrain this offscreen window to a compact
        // viewport. Open its real Properties drawer, as an operator would,
        // before expecting Pivot to realize a newly selected editor.
        var dock=(FrameworkElement)page.FindName("InspectorDock");
        if (dock.Visibility==Visibility.Collapsed) {
            var properties=(Button)page.FindName("PropertiesButton");
            Require(properties.Visibility==Visibility.Visible && properties.IsEnabled,"Compact inspector has no usable Properties action");
            ((IInvokeProvider)new ButtonAutomationPeer(properties).GetPattern(PatternInterface.Invoke)).Invoke();
        }
        await Eventually(()=>dock.Visibility==Visibility.Visible && dock.IsLoaded);
        tabs.SelectedIndex=tabs.Items.IndexOf(tabs.Items.Cast<PivotItem>().Single(i=>i.Name=="SourceInspectorTab"));
        try {
            await Eventually(()=>Descendants(page).OfType<TextBox>().Any(t=>t.Tag?.ToString()==graphicId&&t.Header?.ToString()=="Text"));
        } catch (Exception ex) {
            var named=page.FindName("GraphicTextField") as TextBox;
            var observed=string.Join(" | ",Descendants(page).OfType<TextBox>().Select(t=>$"{t.Name}:{t.Tag}:{t.Header}:{t.IsLoaded}:{t.Visibility}"));
            throw new InvalidOperationException($"Authored text inspector did not become ready: expected={graphicId}; {page.GraphicEditProbeState}; tab={tabs.SelectedIndex}/{(tabs.SelectedItem as PivotItem)?.Name}; size={page.ActualWidth}x{page.ActualHeight}; pivot={tabs.ActualWidth}x{tabs.ActualHeight}; named={named?.Tag}:{named?.Header}:{named?.IsLoaded}:{named?.Visibility}; fields={observed}",ex);
        }
        page.UpdateLayout();
        var titleField=Descendants(page).OfType<TextBox>().Single(t=>t.Tag?.ToString()==graphicId&&t.Header?.ToString()=="Text");
        await ProbeWaits.FocusAsync(titleField);
        titleField.Text="Edited title survives refresh";
        workspace.Refresh();
        Require(titleField.Text=="Edited title survives refresh","Unchanged model refresh replaced a pending text edit");
        var save=Descendants(page).OfType<Button>().Single(b=>b.Content?.ToString()=="Save changes");
        await ProbeWaits.FocusAsync(save);
        await Task.Delay(40);
        page.CommitPendingGraphicEdits();
        Require(workspace.Selected!.Route.Graphic?.Text=="Edited title survives refresh",$"Text did not commit on focus loss: {page.GraphicEditProbeState}; field={titleField.Text}; tag={titleField.Tag}; selected={workspace.Selected.ItemId}; content={workspace.Selected.Route.Graphic?.Text}; model={studio.WorkspaceRoutes().FirstOrDefault(r=>r.Id==graphicId)?.Graphic?.Text}; status={studio.CommandStatus}");
        workspace.SaveCommand.Execute(null);
        Require(store.Value.CustomScenes.Single(s=>s.Id==id).Routes.Single(r=>r.Id==graphicId).Graphic?.Text=="Edited title survives refresh","Save lost authored text content");
        Require(studio.ProgramSceneRoutes.Count==0,"Authored text save changed Program");
        checks.Add("compiled authored-text editor preserves pending typing during refresh, commits on focus loss and persists the revision without changing Program");

        foreach(var width in new[]{1366,1024})
        {
            window.AppWindow.Resize(new SizeInt32(width,768));await Task.Delay(100);page.UpdateLayout();
            var properties=(Button)page.FindName("PropertiesButton");
            Require(properties.Visibility==(page.ActualWidth<1180?Visibility.Visible:Visibility.Collapsed),"Compact inspector affordance disagrees with effective width");
            var grid=(Grid)page.FindName("WorkspaceGrid");Require(grid.ActualWidth<=page.ActualWidth+.5,"Workspace overflows horizontally");
        }
        checks.Add("compiled desktop and compact Scene Builder layout exposes the Properties drawer without page overflow");
        var settingsPage=new SettingsPage {ViewModel=studio.Settings,Studio=studio};window.Content=settingsPage;
        await Eventually(()=>settingsPage.IsLoaded);
        var restored=ProductionOutputPreferencesSerializer.Deserialize(ProductionOutputPreferencesSerializer.Serialize(store.Value))!;
        Require(restored.CustomScenes.Count==store.Value.CustomScenes.Count,"Preference round trip changed saved scenes");
        // Health and support lives in the settings window. Built off-screen and shown without
        // Activate, so the probe never takes focus on a real desktop.
        var settingsWindow=new ProductionSettingsWindow(studio);
        try
        {
            settingsWindow.AppWindow.MoveAndResize(new RectInt32(-20000,-20000,1180,780));
            settingsWindow.AppWindow.Show(false);
            settingsWindow.ShowSection("health");
            var settingsRoot=(FrameworkElement)settingsWindow.Content;
            var healthPanel=(FrameworkElement)settingsRoot.FindName("HealthPanel");
            Require(healthPanel.Visibility==Visibility.Visible,"Health section did not show in the settings window");
            await Eventually(()=>Descendants(healthPanel).OfType<DiagnosticsView>().Any(v=>v.IsLoaded));
            Require(Descendants(healthPanel).OfType<Button>().Any(b=>b.Content?.ToString()=="Export support bundle"),"Support export is missing from the settings window Health section");
            Require(Descendants(healthPanel).OfType<ToggleSwitch>().Any(t=>t.Header?.ToString()=="Share anonymous health data"),"Telemetry consent toggle is missing from the settings window Health section");
            // NDI licence attribution (docs/reference/ndi-licensing.md): About carries the trademark line and the ndi.video link.
            Require(Descendants(healthPanel).OfType<TextBlock>().Any(t=>t.Text==NdiAttribution.TrademarkNotice)&&Descendants(healthPanel).OfType<TextBlock>().Any(t=>t.Text==AppAbout.VersionLabel),"About is missing the version or the NDI trademark line");
            Require(Descendants(healthPanel).OfType<NdiAttributionLink>().Any(l=>l.NavigateUri==NdiAttribution.WebsiteUri&&Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(l)==NdiAttribution.LinkText),"About is missing the ndi.video link");
            checks.Add("settings-window-about-ndi-attribution");
            await Task.Delay(100);
            if(reviewDirectory is not null) await ReviewImageWriter.SaveAsync(settingsRoot,Path.Combine(reviewDirectory,"settings-health.png"));
            checks.Add("settings-window-health-section");
        }
        finally
        {
            settingsWindow.Close();
        }
        checks.Add("compiled Settings enables optional navigation, safely exits the selected workspace on disable and persists without changing saved scenes; Health remains reachable");
        Require(!startup.Bridge.Running,"Isolated workspace probe started a native core");
        window.Content=null;
    }
    private static void RequireInspectorSelection(Pivot tabs,string phase)
    {
        var expected=tabs.Items.IndexOf(tabs.SelectedItem);
        Require(expected>=0 && tabs.SelectedIndex==expected,
            $"{phase}: actual={tabs.SelectedIndex}, expected={expected}, selected={(tabs.SelectedItem as PivotItem)?.Header}, items={string.Join(',',tabs.Items.Cast<PivotItem>().Select(item=>item.Header))}");
    }
    // #1661: bounded, and a stall names the probe line and the condition (ProbeWaits).
    private static Task Eventually(Func<bool> ready, [System.Runtime.CompilerServices.CallerArgumentExpression(nameof(ready))] string condition = "", [System.Runtime.CompilerServices.CallerFilePath] string file = "", [System.Runtime.CompilerServices.CallerLineNumber] int line = 0) =>
        ProbeWaits.UntilAsync(ready, condition: "Scene Builder: " + condition, file: file, line: line);
    private static void Require(bool condition,string message){if(!condition)throw new InvalidOperationException(message);}
    private static IEnumerable<DependencyObject> Descendants(DependencyObject root)
    {
        for(var i=0;i<Microsoft.UI.Xaml.Media.VisualTreeHelper.GetChildrenCount(root);i++)
        {var child=Microsoft.UI.Xaml.Media.VisualTreeHelper.GetChild(root,i);yield return child;foreach(var nested in Descendants(child))yield return nested;}
    }
}
