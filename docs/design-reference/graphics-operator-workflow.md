# Graphics for a one-person panel show

The operator is cutting an eight-camera discussion. Panelists occupy the top two thirds of the picture. A question and its attribution occupy the bottom third. Halfway through the show, the producer supplies a longer question. The operator needs to see whether the last word fits, keep the panelists framed, and put the revised card on air at the right moment.

## Three decisions the desk should make easy

| Operator decision | Professional precedent | CoreVideo application |
| --- | --- | --- |
| “Can I use these words in this look?” | NewBlue Titler Live exposes the selected graphic's data fields in playout, offers structural editing in Designer, and shows Preview and Program separately. [Titler Live playout guide](https://newbluefx.zendesk.com/hc/en-us/articles/4408339372187-Titler-Live-playout-interface-overview) | Load the question on its Q&A row. Edit the shape only when the copy needs a different layout. The row name, loaded copy and queue should travel with the operator into Design and back. |
| “What should move when I pull this edge?” | Viz Artist gives font size and the wrapping boundary separate controls. The text box sets the area for both wrapping and alignment. [Viz Artist text editor](https://docs.vizrt.com/viz-artist-guide/5.0/Text_Editor.html) | Width buys characters per line. Height buys lines. The question, header and attribution retain their type sizes. A separate scale control changes the graphic's overall size on screen. The operator chooses where it overlaps the camera wall. |
| “Which item am I about to change on air?” | Ross XPression can independently select the up-next preview and take an identified sequence item. CoreVideo's own grading screen offers a monitor-only view of the original. [Ross XPression commands](https://help.rossvideo.com/acuity-device/Topics/Protocol/External/XPN/RT-XPN-Comm.html) | Compare the saved row with its draft privately. Save to the row whose name is visible. Use that row's Studio playout controls when the director calls for the graphic. A controller and the on-screen desk should address the same Guest row. |

## Rehearsal

1. In a copy of the show, load a short question and a long question with attribution. Identify the long question by its last few words. Use it for the fit check.
2. Open the Q&A row in Design. In **Shape & layers**, turn on **Edit frame** and drag the width grip, or enter an exact width. Try **Longest waiting** to see a real queued question and its attribution. Return to **Current question** to continue editing. Increase height if the body needs another line. Compare original and draft at the same monitor size to judge the type and margins.
3. Save to the named row. Reopen it and check the question, attribution, hotkey and next item in the queue. A second row using the same starting look should keep its own saved appearance.
4. Show the row from Studio. While it is up, prepare another edit and compare it privately. Check Program before and after the deliberate playout action. Run the next question from the rail without reopening Designer.

The same question at the same type size appears in these two 1920 × 1080 frames from the Windows D3D11 compositor. The gray video source makes the card boundaries visible. The factory 971 × 339 frame ends at “how does the…”. The edited 1700 × 430 frame shows the question through “in sync?” and retains the attribution. [Factory frame](question-card-before.png) · [Reshaped frame](question-card-reshaped.png)

## What would make the next rehearsal faster

**Read the queue against the actual design.** A producer can enter a question that meets the 256-byte feed limit and still lose its final words on a tight card. A rehearsal view could render each queued question at its saved placement, flag the ones whose glyphs are clipped, and jump straight to the first problematic card. Word count alone cannot answer that question.

**Judge a look against the scene it will cover.** A private composite of the operator's chosen panel scene, tile names and draft card would reveal when an attribution crosses a nameplate. Guides for thirds and title-safe could be optional. The operator should retain the final call on placement and overlap.
