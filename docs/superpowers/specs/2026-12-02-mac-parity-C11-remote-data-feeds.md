# C11 Remote data feeds on the Mac

Date 2026-12-02. Verified read-only against `origin/main` 8c80791d and `origin/feat/graphics-operate` 8a460dff
(PR #1285, unmerged). Nothing was built or run. Fits the approved C8 (rail) and C9 (Graphics tab = Manage | Library) specs.
`M/` = `mac-shell/Sources/CoreVideoProShell/`, `MC/` = `native-shell/CoreVideoPro.MediaCore/Services/`,
`W/` = `native-shell/CoreVideoPro.WinUI/`. "1.3" means the branch.

"Feed" here means a remote data source. The 1.3 "feed rows" (Q&A question, Headline, `GraphicsPlayoutService.Feeds.cs`) are
OHG show-engine rows and are out of scope.

## 1. Capabilities to match

| ID | The operator must be able to | Windows | Mac today (main) |
|---|---|---|---|
| GFX-42 | Pull data from a published Google Sheets tab (CSV), an RSS 2.0 feed, a flat HTTPS JSON array, or a custom JSON API with a rows pointer and column mappings; poll every 5 to 300 s; Refresh now | `MC/GraphicsFeedTransport.cs`, `GraphicsFeedPoller.cs`, `GraphicsFeedMapping.cs`; dialog `W/Controls/GraphicsBuilderControl.Feeds.cs` | Missing. "Remote feeds…" is disabled (`M/GraphicsDataSheets.swift:97`); remote rows are flagged unplayable (`M/GraphicsDocument.swift:64-69`) |
| GFX-42 | Save a bearer token for a custom feed on this computer only; replace or remove it | `MC/GraphicsFeedCredentials.cs`, `W/Services/GraphicsFeedCredentialStore.cs` | Missing. `M/KeychainStore.swift` exists and names feeds as a planned user |
| GFX-43 | Receive numbered complete snapshots from a WSS producer; Reconnect now; at most four enabled | `MC/GraphicsPushTransport.cs`, `GraphicsPushFeedCoordinator.cs`, `GraphicsFeedSnapshot.cs` | Missing. `feeds` and `feedSequence` are validated and preserved only (`GraphicsDocument.swift:380-391, 615-649`) |
| GFX-42/43 | Make a table or crawl from a feed; see feed state, last success, data age, next check; Publish data, or Live follow feed updates | `MC/GraphicsPlayoutService.Data.cs:45-97`, `W/Controls/GraphicsFeedStatusText.cs`, 1.3 `W/Controls/GraphicsRailData.cs:335-430` | Local files only (`M/GraphicsPlayout+Data.swift`); push ids are refused for local data (`:62`) |
| 1.3 | Open a show whose feed arrived with "address needed"; enter the address before enabling | 1.3 `GraphicsFeedPoller.cs` `AddressNeeded` | Missing |

## 2. Operator jobs

1. An assistant updates scores or a run-of-show in a Google Sheet; the leaderboard on Program follows without the
   operator retyping anything.
2. A headline crawl runs from the client's RSS feed for a three-hour show.
3. A scoring vendor pushes results over a WebSocket with a token; the lower-third table changes within a second.
4. The feed breaks mid-show. Program keeps the last good data, and the operator sees which feed failed and why.

## 3. Windows security rules (the contract)

Every rule below is read from the files named in section 1.

**Address, at save and again before every request**
- `https` (`wss` for push), port 443 only, no user info, no fragment, at most 2,048 characters saved (4,096 on a hop).
- Host: an IP literal must be public; a name must contain a dot and must not end in `.local` or `.localhost`.
- No query string, except Sheets, which must be exactly `https://docs.google.com/spreadsheets/d/e/<id>/pub` with
  `output=csv`, a numeric `gid`, optional `single=true`, and nothing else or repeated.

**Connection**
- The host is resolved once; if any returned address is not public, or none is returned, the request is refused; the
  socket then dials those same addresses (`ConnectPublicAsync`). There is no second lookup, so DNS rebinding has no gap.
- Public means: IPv4 outside 0/8, 10/8, 100.64/10, 127/8, 169.254/16, 172.16/12, 192.0.0/24, 192.0.2/24, 192.88.99/24,
  192.168/16, 198.18/15, 198.51.100/24, 203.0.113/24 and 224/3 upward; IPv4-mapped IPv6 is unwrapped first; IPv6 only
  inside 2000::/3 with no scope id, excluding 2002::/16, 2001:0000::/23, 2001:db8::/32 and 3ff0::/12.
- No proxy, no cookies, no automatic redirects, no automatic decompression. TLS uses system trust and the host name.

**Redirects**
- Sheets, RSS, JSON: followed by hand, at most 3, only 301/302/303/307/308, each hop re-checked against the address
  and public-address rules. A Sheets hop must stay on `docs.google.com` or `*.googleusercontent.com`.
- Custom API pull: any 3xx is refused ("Custom graphics feeds do not follow redirects."). Push: never followed.

**Response**
- Body at most 1 MiB, enforced on `Content-Length` and while streaming; `gzip` is the only accepted encoding and the
  decoded size has the same limit; strict UTF-8. Whole fetch deadline 10 s.
- Data: at most 1,000 rows, 32 columns, 4,096 characters per cell, unique non-empty keys. Flat JSON depth 4; custom JSON
  depth 24, duplicate property names refused, pointers at most 512 characters and 16 tokens, scalar values only.
  RSS: DTD prohibited, no external resolver, version 2.0 only.
- Push: text frames only; any negotiated WebSocket extension is refused; a message is at most 1 MiB, 128 fragments and
  10 s to assemble; per feed at most 2 MiB and 20 messages in any second, counted across reconnects. Envelope is exactly
  `schemaVersion: 1`, `sequence` 1 to 2^53-1, `rows`. A lower sequence is stale; the same sequence with different rows is
  rejected; columns must match the accepted set. Staged at most once a second.

**Credentials**
- Bearer tokens only, for Custom API pull and push only; 1 to 4,096 characters from `A-Z a-z 0-9 - . _ ~ + /` plus
  trailing `=`.
- The show file holds a random 32-hex reference, never the token. The token is stored encrypted for this Windows user
  (DPAPI) with the show id, feed id, format and address, and is returned only when all four still match. Changing the
  address or format drops the reference. A replaced or removed token's entry is deleted.
- A feed with a reference but no usable token stops before any connection ("credentials-required").
- The header is sent only inside the TLS session to the validated address, and never on a redirect.
- Failures are fixed words (`timeout`, `invalid-data`, `rejected`, `credentials-required`, `unavailable`, `idle`); no
  URL, header or body text reaches a status line.
- Export never carries a token or the enabled flag, and leaves the address out when it looks secret (1.3
  `GraphicsShowExport.cs:34-52`).

**On air**
- New feeds start disabled. Accepted data is staged in the show file; it reaches Program only through Publish data or a
  row with Live follow on. Data that a bound row cannot use is rejected whole. Any failure keeps the last accepted data.
- Poll backoff: interval x 2^n, capped at 300 s; "stale" after two intervals (30 s for push); push reconnects after 60 s
  with nothing accepted, retry 5 s x 2^n capped at 300 s.

## 4. macOS constraints and how the Mac meets each rule

- **`URLSession` cannot meet the connection rule.** It does not let the caller choose or see the address before the
  request is sent; `URLSessionTaskTransactionMetrics.remoteAddress` arrives after the bearer has gone. The Mac social
  transport (`M/SocialHTTP.swift`) uses `URLSession` safely only because its hosts are fixed. The earlier Mac graphics
  design named this as the open risk (`docs/superpowers/specs/2026-11-15-mac-graphics-shell-design.md:490-494`).
- **Proposed: one vetted connection type on Network.framework.** Resolve with `getaddrinfo` off the main actor; apply
  the public predicate to every result; open `NWConnection` to the address itself with TLS, the original host as the
  TLS server name, system trust, and `preferNoProxies`. Over it run a small HTTP/1.1 GET reader (Content-Length or
  chunked, bounded, gzip by hand) and, for push, the WebSocket upgrade and frame reader. Because we parse every
  response, redirects, cookies, decompression and extensions are off by construction rather than by configuration.
  Windows also pins HTTP/1.1 (`RequestVersionExact`), so nothing is lost.
- **Address parsing differs between `System.Uri` and Foundation `URL`** (IDN, default port, percent-encoding). The Mac
  validator is a pure function tested on shared vectors and refuses anything it cannot reduce to ASCII scheme, host,
  port and path.
- **Keychain replaces DPAPI.** One generic-password item per reference in the login Keychain: service
  `CoreVideoPro.graphics-feed`, account = the reference, value = JSON of show id, feed id, format, address, token; not
  synchronised to iCloud. Same four-way match on read; same delete on replace. Reads run off the main actor, because
  the Keychain can block on a prompt. A locked Keychain or a denied prompt is "credentials-required".
- **Tokens stay out of everything else.** Not in prefs, the show file, logs, the support bundle
  (`M/SupportBundleSecrets.swift`), `/snapshot` or control replies. The token field is a secure field that is never
  refilled.
- **No new permission.** The shell is not sandboxed (`scripts/macos-shell.entitlements` has device keys only). Private
  ranges are refused before dialling, so the Local Network prompt should never appear.
- **RSS.** `XMLParser` with external entities off, and any DOCTYPE refused, to match "DTD prohibited".
- **Untrusted text on air.** Feed cells are text bound to template fields through the existing data path
  (`M/GraphicsDataTable.swift`, `GraphicsLocalData.swift`); the limits above bound what can reach a graphic.

## 5. Proposed Mac workflow

**Where it lives.** The Graphics tab gains a third segment, **Manage | Library | Data**. Data lists every dataset in the
show, local files and remote feeds together, with the detail on the right. Today's "Data table…" and "Data crawl…"
sheets move here, so a Mac operator has one place for data instead of a modal dialog inside the Builder. The C8 rail stays
docked.

```
┌ Graphics ─ [ Manage | Library | Data ] ───────────────────────────────── [+ ▾] ┐
│ DATA                         │ Scores sheet                    [ Enabled ◉ ]   │
│ ● Scores sheet    fresh  12s │ Type     Published Google Sheets CSV            │
│ ● Headlines RSS   stale  2m  │ Address  https://docs.google.com/…/pub?gid=0…   │
│ ◐ Vendor push     retrying   │ Row key  [team      ]   Every [15] s            │
│ ○ results.csv     local      │ Token    Saved in the Keychain on this Mac  [Remove]
│                              │ ──────────────────────────────────────────────  │
│                              │ Feed fresh · last success 7:42 PM · data age 12s│
│                              │ Next check 7:42:27 PM                           │
│                              │ 8 rows · 4 columns   team (text) · pts (number) │
│                              │ [Check Now] [Refresh Now]  [Create Table…] [Create Crawl…]
└──────────────────────────────┴────────────────────────────────────────────────┘
```

**Setting up.** `+` offers Google Sheet, RSS, JSON, Custom API (pull), Custom API (push), Local file. Fields appear by
type as on Windows (rows pointer and column mappings for pull; token for pull and push; no interval for push). Save
validates the address and shows the refusal inline. **Check Now** fetches once and shows the first rows without saving
data or enabling anything; Windows has no such step and requires enabling to see data. Enable is a separate switch.

**Live.** A data row's card in the rail shows a state dot and one line ("fresh 12 s", "stale", "failed: Feed
unavailable"), with **Refresh**, **Publish data** and the **Live follow feed updates** switch, as the 1.3 rail's DATA
card. A feed that fails or goes stale turns the dot amber and adds one line to the Studio health readout. The Graphics
menu carries Refresh Feed (Cmd-R in the Data segment) and Publish Data.

**Errors.** Windows' words, with "this computer" written "this Mac" (C12 ruling). Never an alert. A feed imported
with "address needed" opens with the Address field focused and Enable dimmed with the reason.

**Differences from Windows, and why.** A list-and-detail segment in place of a modal dialog (it must stay open beside
the rail during a show); Check Now; local and remote data in one list; a health line.

## 6. Behaviour that must be identical to Windows

- Every rule in section 3, including the exact address ranges and limits.
- Show file: `feeds[]` (`id, name, format, endpoint, keyColumn, enabled, pollSeconds, generation, mapping,
  credentialReference, addressNeeded`), `dataSources[].feedSequence`, `dataBinding.remote` and `liveFollow`, key for key.
  A Windows reference never resolves on a Mac; the feed reads "Authorize this feed on this Mac".
- Save refusals (`MC/GraphicsWorkspaceLibrary.Feeds.cs`): the generation fence, the fifth push feed, "Use a new feed for
  a different WebSocket endpoint, format or row key."
- Status text (`GraphicsFeedStatusText.Describe`) and the stage outcomes Updated, Unchanged, Rejected,
  WatermarkAdvanced, StaleSequence.
- Remote: `graphics.data.publish` gives the same result for a remote row; unblocking it is C13. There are no
  feed-specific remote actions on either platform.

## 7. What must be built, by layer

- **Shared core, Metal, Mac Zoom engine, packaging.** Nothing. Windows does all of this in the shell.
- **Mac shell, pure ports.** Definition validity, address validation, the public predicate, poll schedule and backoff,
  JSON Pointer mapping, snapshot envelope and sequence rules, RSS reading, status text, save rules.
- **Mac shell, transport.** The vetted connection, HTTP/1.1 reader, WebSocket reader with the receive budget, resolver
  and trust seams for tests.
- **Mac shell, credentials.** Keychain store with the binding rule; token entry and removal.
- **Mac shell, playout.** Stage and follow in `M/GraphicsPlayout+Data.swift`; remove the `needsFeedPlayback` gate; one
  main-actor tick driving pollers and push coordinators.
- **Mac shell, screens.** Data segment, rail data card, health line, menu items.
- **Contracts.** New `contracts/graphics-shell/feeds.vectors.json` (none exists today) covering addresses, address
  ranges, mapping, snapshots, schedules and status text, run by C# and Swift. Additive Windows test work only.
- **Remote control.** C13.

## 8. How it is verified

- **Vectors** for every pure rule, including each address-range boundary and hostile addresses.
- **Transport against a local TLS server with a test root and an injected resolver:** a name resolving to loopback, to
  a private range, to mixed public and private, to IPv4-mapped loopback; a resolver that answers public then private
  (exactly one lookup, and the dial uses it); wrong host name and untrusted certificate; each redirect rule; endless
  body, gzip bomb, slow body past 10 s; compressed or binary WebSocket frames, oversize and over-budget messages. The
  six cases of `GraphicsPushTransportTlsTests` are ported by name.
- **Credentials.** The header appears only on the bound connection; a missing token makes no connection; an address or
  format change orphans the token; a scan of logs, the support bundle and `/snapshot` after a full run finds no token.
- **On air (headless core, Program read back).** A feed update with Live follow off leaves Program unchanged; Publish
  changes it; Live follow changes it without a click; a failed or oversized update leaves the last picture.
- **Needs a person.** A real published Sheet and RSS feed over an hour; a signed build reading the Keychain without a
  prompt; unplugging the network mid-show.

## 9. Size, dependencies, order

**L** (the inventory said M). The logic is about 1,300 C# lines to port, but the connection rule cannot use
`URLSession`, so the Mac needs its own small HTTP and WebSocket reader and the tests to trust it.

Waits for: C9's row model and tab for the screens; #1285 for `addressNeeded` and the rail card. The pure ports,
transport and Keychain store wait for nothing and can start now. Unblocks: feeds in C12b import, remote data in C13.

Order, each shippable: one-day transport spike; vectors and pure ports; transport and credentials with their tests;
pull feeds with the Data segment; push feeds; rail card and health line.

## 10. Decisions for the owner

1. **Connection.** (a) Our own vetted connection on Network.framework, confirmed by a one-day spike [recommended, the
   only option that meets the Windows rule exactly]; (b) the system `libcurl` with the address pinned, through a C shim;
   (c) `URLSession` with a pre-flight lookup, shipped with a written limitation (a second lookup can differ).
2. **Home.** (a) A Data segment in the Graphics tab holding local and remote data [recommended]; (b) a sheet opened
   from Library, as Windows' dialog.
3. **Check Now before enabling.** (a) Add it [recommended]; (b) match Windows.
4. **Feeds on the local network.** Windows refuses private addresses, so a scoreboard on the venue LAN cannot be a
   feed. (a) Keep the refusal on Mac [recommended; relaxing it is a cross-platform security decision]; (b) raise it for
   both platforms as a separate item.
5. **Token storage.** (a) This Mac only, no iCloud Keychain [recommended, matches Windows]; (b) allow sync.
6. **Live follow on a remote feed.** (a) As Windows, off by default, with a one-line note under the switch that
   updates reach Program unreviewed [recommended]; (b) no note.

## 11. Routing

Per `ROUTING.md`. The final whole-branch review is fable.

| Work package | Layer | Implementer | Reviewer | Why |
|---|---|---|---|---|
| Transport spike: vetted address, TLS name, HTTP and WebSocket over `NWConnection` | Mac shell | opus | fable | Decides the design of a network client; a wrong answer is a security hole |
| `feeds.vectors.json` and the C# tests that run it | contracts, Windows tests | sonnet | opus | Transcription, but the vectors define the security contract |
| Address validation and public-address predicate in Swift | Mac shell | opus | opus, plus a fable pass before release | Security-sensitive: the SSRF and rebinding rules |
| Vetted connection, HTTP/1.1 reader, redirect handling, body limits | Mac shell | opus | opus, adversarial, plus a fable pass before release | Hand-written parser on untrusted network input |
| WebSocket reader, receive budget, push coordinator | Mac shell | opus | opus, plus a fable pass before release | Untrusted frames; concurrency between reader and main actor |
| Keychain credential store, token entry, redaction checks | Mac shell | opus | opus, plus a fable pass before release | Credentials and redaction |
| Ports: poll schedule, mapping, snapshot rules, RSS, status text, save rules | Mac shell model | sonnet | sonnet; opus for RSS and mapping | Vector-backed ports; two parse untrusted data |
| Stage, publish and Live follow wiring | Mac shell | sonnet | opus | Decides when feed text reaches Program |
| Data segment, rail data card, health line, menu items | Mac shell screens | sonnet | sonnet | Shell feature from a precise plan with snapshot tests |
| Program read-back runs and the live Sheet and RSS soak | verification | opus | none (controller reviews results) | Evidence runs |
| Snapshot fixtures, wording constants | mechanical | haiku | sonnet | Mechanical |

## 12. Not verified

- Nothing was built. That `NWConnection` to an IP address validates the certificate against a server name set on its
  TLS options, that it ignores proxies with `preferNoProxies`, and that Network.framework's own WebSocket protocol
  exposes the handshake response (if it does, the hand-written frame reader is unnecessary). The spike settles all three.
- That Windows uses HTTP/1.1: inferred from `RequestVersionExact` with the default request version.
- That no template treats a data cell as an image path or URL (the "text only" claim in section 4).
- That the Local Network prompt never appears, and that a notarised build reads its Keychain items without a prompt.
- That `XMLParser` reports a DOCTYPE in a way that lets the reader refuse it.
- Whether the Mac support bundle and `/snapshot` include the show file's feed addresses; an address can itself be
  sensitive, and Windows' handling was not traced either.
- The Windows redirect loop does not re-apply the "no query string" rule to a redirect target; ported as is, not
  judged.
- The exact 1.3 rail DATA card layout and words beyond `GraphicsRailData.cs:335-430`.
- Whether `graphics.data.publish` is in the main manifest or only 1.3.
- The proposed shortcuts and the Studio health line against existing bindings (`M/StudioHealth.swift`).
- Apple API statements are from memory, not fetched.
