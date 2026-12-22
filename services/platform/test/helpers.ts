import { exports } from "cloudflare:workers";

export const ORIGIN = "https://manage.test";

/** One request through the Worker's fetch handler. Redirects are asserted, never followed. */
export function mg(path: string, init?: RequestInit): Promise<Response> {
  return exports.default.fetch(new Request(ORIGIN + path, { redirect: "manual", ...init }));
}
