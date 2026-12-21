// Loads the platform's TypeScript modules from a plain Node script (Node 22.15+, no build step).
// Shared by scripts/device-client.mjs and scripts/lease-vectors.mjs.
import { existsSync, readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";

/**
 * Loads a TypeScript module. Node's own type stripping handles erasable syntax only, and the shared
 * verifiers use a parameter property (`TokenError`) and extensionless relative imports, so a
 * synchronous module hook (module.registerHooks, Node 22.15+) resolves `./x` to `./x.ts` or
 * `./x/index.ts` and transforms `.ts` files with module.stripTypeScriptTypes in `transform` mode.
 * The shared verifiers stay exactly as they are. `relative` resolves against `baseUrl` (the
 * caller's `import.meta.url`).
 */
let hooked = false;
export async function loadTs(relative, baseUrl) {
  const mod = await import("node:module");
  if (typeof mod.registerHooks !== "function" || typeof mod.stripTypeScriptTypes !== "function") {
    throw new Error(`Node ${process.versions.node} lacks module.registerHooks / stripTypeScriptTypes; use Node 22.15 or later`);
  }
  if (!hooked) {
    hooked = true;
    mod.registerHooks({
      resolve(spec, ctx, next) {
        if (spec.startsWith(".") && ctx.parentURL?.endsWith(".ts") && !/\.[cm]?[jt]s$/.test(spec)) {
          for (const candidate of [`${spec}.ts`, `${spec}/index.ts`]) {
            const url = new URL(candidate, ctx.parentURL);
            if (existsSync(fileURLToPath(url))) return { url: url.href, format: "module", shortCircuit: true };
          }
        }
        return next(spec, ctx);
      },
      load(url, ctx, next) {
        if (!url.startsWith("file:") || !url.endsWith(".ts")) return next(url, ctx);
        const source = readFileSync(fileURLToPath(url), "utf8");
        // stripTypeScriptTypes is marked experimental; keep its one-line warning off the output.
        const emit = process.emitWarning;
        process.emitWarning = (w, ...rest) => (String(w).includes("stripTypeScriptTypes") ? undefined : emit.call(process, w, ...rest));
        try {
          return { format: "module", source: mod.stripTypeScriptTypes(source, { mode: "transform" }), shortCircuit: true };
        } finally {
          process.emitWarning = emit;
        }
      },
    });
  }
  return import(new URL(relative, baseUrl).href);
}
