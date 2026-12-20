// Workers Rate Limiting (lifted from services/remote-gateway/src/index.ts overLimit), but an
// unbound limiter fails closed: a missing binding is a deploy mistake, and it must not open the
// door. Tests can opt out with TEST_NO_LIMITS=1.
import { env } from "cloudflare:workers";
import { log } from "./http";

/** true when the request is over its rate limit (or the limiter is missing outside tests). */
export async function overLimit(limiter: RateLimit | undefined, key: string): Promise<boolean> {
  if (!limiter) {
    if (env.TEST_NO_LIMITS === "1") return false;
    log("ratelimit-unbound");
    return true;
  }
  const { success } = await limiter.limit({ key });
  return !success;
}
