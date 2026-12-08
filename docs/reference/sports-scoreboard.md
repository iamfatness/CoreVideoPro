# Windows scoreboards and game clocks

In **Graphics → Design → New design**, choose **Countdown** or **Scoreboard**. Select a sport, enter the period length, and name the graphic. Basketball starts at 12 minutes, football at 15 and hockey at 20. Use the duration your league plays. In the Designer, edit the team names, type and colors. **Frame presets** can widen the graphic or give it one-third of the canvas height while preserving the type size. Choose **Save to playlist** to put it in Studio.

In the Studio graphics rail, open **Data**. **Start** runs the countdown. **Stop** holds the remaining time, and Start resumes from there. **Reset** restores the configured duration. **Show** and **Hide** control visibility independently. Use the team buttons during play and **Edit score and period** to correct the score or enter overtime. On-air corrections update the current graphic in place.

## External control

Use the Windows control server at `POST http://127.0.0.1:8011/invoke`. The `graphics.playlist.list` action returns the row IDs. For a scoreboard with row ID `varsity`, send either of these JSON bodies.

```json
{"action":"graphics.scoreboard.set","args":["varsity",52,48,"Q3"]}
```

```json
{"action":"graphics.playlist.clock.sync","args":["varsity",87500,false]}
```

Time is in milliseconds and must fit the configured period. A stopped sample holds that exact value. A running sample counts down from it. The graphic rounds up to whole seconds for display. Sources sending running samples should stop the clock on feed loss and handle reconnects. The operator controls when the graphic appears.

## Daktronics All Sport 5000 via Dakbot

The bundled adapter reads the venue's Dakbot bridge over HTTP. The bridge receives the All Sport RTD serial feed. Select the same sport on the bridge and the Studio row. [Dakbot bridge and JSON interface](https://github.com/chrissabato/dakbot)

Run the following in the Windows build folder with the bridge address and the playlist row ID.

```powershell
.\node\node.exe .\daktronics-scoreboard.mjs http://BRIDGE/data varsity basketball
```

Use `basketball`, `football` or `hockeylacrosse`. The adapter labels basketball and football segments Q1, Q2, etc. and hockey periods P1, P2, etc. It polls 250 milliseconds after the previous response and applies confirmed clock values. A disconnected bridge leaves the last confirmed time on screen. Stop the adapter with Ctrl+C before switching to manual scoring. Venues using the DakLink serial or UDP TV Feed need a separate interface. [Daktronics TV Feed setup](https://www.daktronics.com/en-us/support/kb/000026101)

Validation used a simulated bridge and native Windows graphics playout. An actual All Sport console and venue bridge still need a rehearsal.
