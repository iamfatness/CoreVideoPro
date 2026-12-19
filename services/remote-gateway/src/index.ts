// CVP Remote gateway: Worker entry. Routes /show/<showId>/* to that show's ShowRoom Durable
// Object; everything else is the static remote web app in public/ (Workers static assets).

export { ShowRoom } from "./show-room";

const SHOW_ID_RE = /^[A-Za-z0-9_-]{3,64}$/;
const ROUTE_RE = /^(cvp|client|invites|invites\/[A-Za-z0-9_-]{1,32}|health|provision)$/;

function notFound(): Response {
  return new Response(JSON.stringify({ error: "not-found" }), {
    status: 404,
    headers: { "content-type": "application/json; charset=utf-8" },
  });
}

export default {
  async fetch(request: Request, env: Env): Promise<Response> {
    const url = new URL(request.url);
    const m = /^\/show\/([^/]+)\/(.+)$/.exec(url.pathname);
    if (!m) return notFound();

    const showId = decodeURIComponent(m[1]);
    const route = m[2];
    if (!SHOW_ID_RE.test(showId) || !ROUTE_RE.test(route)) return notFound();

    // Identity of the route travels in headers we set here; any client-supplied copies are replaced.
    const headers = new Headers(request.headers);
    headers.set("x-cvp-show-id", showId);
    headers.set("x-cvp-route", route);
    const forwarded = new Request(request, { headers });

    return env.SHOW_ROOM.getByName(showId).fetch(forwarded);
  },
} satisfies ExportedHandler<Env>;
