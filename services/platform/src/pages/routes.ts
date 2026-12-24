// R3 console pages (docs/reference/platform-api.md C7). Auth kind "public": a page that needs a
// session redirects a signed-out visitor to `/` with `next` itself (pageSession), and every action
// on it goes through the session-csrf API routes. One registry id per path (ids are unique), all
// filed under R3.

import type { RouteDef } from "../router";
import { activatePage } from "./activate";
import { connectShowPage } from "./connectShow";
import { invitePage } from "./invite";
import { orgPage } from "./org";
import { platformPage } from "./platform";
import { privacyPage, termsPage } from "./legal";
import { serversPage } from "./servers";
import { rootPage } from "./signIn";
import { welcomePage } from "./welcome";

export const PAGE_ROUTES: RouteDef[] = [
  { id: "R3", method: "GET", pattern: "/", auth: "public", handler: rootPage },
  { id: "R3-privacy", method: "GET", pattern: "/privacy", auth: "public", handler: privacyPage },
  { id: "R3-terms", method: "GET", pattern: "/terms", auth: "public", handler: termsPage },
  { id: "R3-welcome", method: "GET", pattern: "/welcome", auth: "public", handler: welcomePage },
  { id: "R3-activate", method: "GET", pattern: "/activate", auth: "public", handler: activatePage },
  { id: "R3-invite", method: "GET", pattern: "/invite", auth: "public", handler: invitePage },
  { id: "R3-org", method: "GET", pattern: "/org", auth: "public", handler: orgPage },
  { id: "R3-platform", method: "GET", pattern: "/platform", auth: "public", handler: platformPage },
  { id: "R3-connect", method: "GET", pattern: "/org/shows/:id/connect", auth: "public", handler: connectShowPage },
  { id: "R3-servers", method: "GET", pattern: "/platform/servers", auth: "public", handler: serversPage },
];
