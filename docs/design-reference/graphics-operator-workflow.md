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

## Build a new graphic and hand it to the operator

1. In Graphics, choose **New design**, start from **Title**, give the graphic a name and choose **Create design**.
2. Open **Variables**. Give each field a label an operator will recognize and choose which fields appear in Studio. For a panel opener, publish the headline and keep the show strap fixed. Apply the variable options.
3. Choose **Test as operator**. Click the headline in the picture to focus its field, type alternate copy, and use **Play in**, **Hold** and **Play out**. Toggle **Preview scene** to see the graphic over the shot prepared in Studio.
4. Choose **Done testing** to return to the authored copy. **Save to playlist** makes the graphic available as a row. Cue it to Preview, take the shot, and hide the row when the director calls for it.

The [Studio Hour panel opener](studio-hour-panel-opener.cvpgraphics) is the exported graphic from this workflow. Import it from Graphics Manage to try the published **Panel headline** field with the fixed Studio Hour strap.

![Exported panel opener rendered on a neutral slate background](studio-hour-panel-opener.png)

## Check every audience question before air

Choose **Rehearse…** on the Q&A row, then **Check queue…**. The Windows text renderer checks the current question and waiting items at the draft's size and placement. It reports the question and attribution separately and puts flagged items first. Select a result to see that copy privately. The selection preserves the queue position. Return to the shape controls to widen the card or make it taller, then run the check again.

The camera wall, tile names and crawl make it possible to judge overlap in the private monitor. Their placement stays under the operator's control. This 1920 × 1080 capture uses eight synthetic camera feeds and the Studio Hour graphics.

![Eight named camera tiles over an audience question and crawl in the private monitor](studio-hour-private-rehearsal.png)
