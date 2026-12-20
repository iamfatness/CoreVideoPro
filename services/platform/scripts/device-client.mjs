#!/usr/bin/env node
// Test device client for the platform's machine APIs (docs/reference/platform-api.md R1, R37, R38,
// R40-R42, C2, C3). Node 22.15+ with no dependencies and no build step: it loads the protocol code
// (scripts/lib/deviceClient.ts) and the reference verifiers (src/verify/) as TypeScript through a
// small module hook (see `loadTs` below). Usage: node scripts/device-client.mjs --help
//
// The state file holds the machine's private key, its refresh credential and access token. It is
// git-ignored (.device-client.json, .device-client.jwks.json); never paste it anywhere. This script
// never prints the key, the refresh credential or the access token.
import { existsSync, readFileSync, renameSync, rmSync, writeFileSync } from "node:fs";
import { hostname, platform } from "node:os";
import { fileURLToPath } from "node:url";

const USAGE = `Usage: node scripts/device-client.mjs <command> [options]

Commands:
  sign-in --base <url> --product pro|edge|volt-server --name <name> [--kind venue|cloud] [--issuer <iss>]
            Device sign-in (R37, R38): prints the code and the address to approve it at, polls
            until approved, saves the machine's state, and caches the platform JWKS beside it.
  lease     Renews the lease (R41; refreshes the access token first when it has expired, R40).
  check     Verifies the saved lease offline against the cached JWKS (C2). No network.
            Exit 0: "lease valid, expires <ISO date>, tier <tier>". Exit 2: invalid or no state.
  sign-out  Signs the machine out (R42) and deletes the state file.

Options:
  --state <path>   State file (default ./.device-client.json). The JWKS cache is saved next to it
                   as <name>.jwks.json. Both are git-ignored; the state holds a private key.
  --issuer <iss>   Expected lease issuer (default https://manage.corevideo.io, the ISSUER var).
  -h, --help       This text.`;

const PRODUCTS = ["pro", "edge", "volt-server"];
const KINDS = ["venue", "cloud"];

/** Exit codes: 0 ok, 1 usage or platform error, 2 lease invalid (check only). */
class UsageError extends Error {}

function parseArgs(argv) {
  const out = { command: undefined, opts: {} };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === "-h" || a === "--help") {
      out.opts.help = true;
    } else if (a.startsWith("--")) {
      const name = a.slice(2);
      const value = argv[i + 1];
      if (value === undefined || value.startsWith("--")) throw new UsageError(`--${name} needs a value`);
      out.opts[name] = value;
      i++;
    } else if (out.command === undefined) {
      out.command = a;
    } else {
      throw new UsageError(`unexpected argument: ${a}`);
    }
  }
  return out;
}

const KNOWN = {
  "sign-in": ["base", "product", "name", "kind", "issuer", "state"],
  lease: ["state"],
  check: ["state"],
  "sign-out": ["state"],
};

/**
 * Loads a TypeScript module. Node's own type stripping handles erasable syntax only, and the shared
 * verifiers use a parameter property (`TokenError`) and extensionless relative imports, so a
 * synchronous module hook (module.registerHooks, Node 22.15+) resolves `./x` to `./x.ts` or
 * `./x/index.ts` and transforms `.ts` files with module.stripTypeScriptTypes in `transform` mode.
 * The shared verifiers stay exactly as they are.
 */
let hooked = false;
async function loadTs(relative) {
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
  return import(new URL(relative, import.meta.url).href);
}

function jwksPathOf(statePath) {
  return statePath.endsWith(".json") ? `${statePath.slice(0, -5)}.jwks.json` : `${statePath}.jwks.json`;
}

/** Writes JSON through a temp file and a rename, so a crash never leaves half a state file. */
function writeJson(path, value) {
  const tmp = `${path}.tmp`;
  writeFileSync(tmp, JSON.stringify(value, null, 2) + "\n", { mode: 0o600 });
  renameSync(tmp, path);
}

function readState(path) {
  if (!existsSync(path)) throw new UsageError(`no state file at ${path} (run sign-in first)`);
  let s;
  try {
    s = JSON.parse(readFileSync(path, "utf8"));
  } catch {
    throw new UsageError(`state file ${path} is not JSON`);
  }
  const ok =
    s && typeof s === "object" && typeof s.base === "string" && typeof s.issuer === "string" && typeof s.lease === "string" &&
    typeof s.access === "string" && typeof s.refresh === "string" && typeof s.machine_id === "string" &&
    s.key && typeof s.key === "object" && typeof s.key.d === "string" && typeof s.key.x === "string" && typeof s.key.y === "string";
  if (!ok) throw new UsageError(`state file ${path} is not a device-client state`);
  return s;
}

function osName() {
  const p = platform();
  return p === "win32" ? "windows" : p === "darwin" ? "macos" : p;
}

function realIo(statePath) {
  return {
    fetch: (url, init) => fetch(url, { ...init, redirect: "manual" }),
    sleep: (ms) => new Promise((r) => setTimeout(r, ms)),
    save: (state) => writeJson(statePath, state),
  };
}

async function signIn(c, opts, statePath) {
  if (!opts.base) throw new UsageError("sign-in needs --base <url>");
  if (!PRODUCTS.includes(opts.product)) throw new UsageError(`sign-in needs --product ${PRODUCTS.join("|")}`);
  const name = opts.name ?? hostname();
  if (!name || name.length > 80) throw new UsageError("--name must be 1-80 characters");
  if (opts.kind !== undefined && !KINDS.includes(opts.kind)) throw new UsageError("--kind must be venue or cloud");
  const io = realIo(statePath);
  const key = await c.createMachineKey();
  const code = await c.requestDeviceCode(io, opts.base, key, { product: opts.product, name, os: osName(), kind_hint: opts.kind ?? null });
  console.log(`Code: ${code.user_code}`);
  console.log(`Approve it at ${code.verification_uri_complete}`);
  console.log(`(or open ${code.verification_uri} and type the code). Waiting...`);
  const state = await c.pollForGrant(io, opts.base, key, code, { issuer: opts.issuer ?? c.DEFAULT_ISSUER, product: opts.product });
  writeJson(jwksPathOf(statePath), await c.fetchJwks(io, state.base));
  console.log(`Signed in: machine ${state.machine_id} in ${state.org.name}${state.show ? `, show ${state.show.name}` : ""} (${state.kind}).`);
  console.log(`State saved to ${statePath}; JWKS cached in ${jwksPathOf(statePath)}.`);
}

async function lease(c, statePath) {
  const state = readState(statePath);
  const io = realIo(statePath);
  const answer = await c.renewLease(io, state);
  // Renewal is online anyway: refresh the cache too, so a rotated signing key is known offline.
  writeJson(jwksPathOf(statePath), await c.fetchJwks(io, state.base));
  console.log(`lease renewed, tier ${answer.tier}${answer.reason ? ` (${answer.reason})` : ""}, renew after ${answer.renew_after}, expires ${answer.expires}`);
}

async function check(c, statePath) {
  let state;
  let jwks;
  try {
    state = readState(statePath);
    const jp = jwksPathOf(statePath);
    if (!existsSync(jp)) throw new UsageError(`no cached JWKS at ${jp} (run sign-in or lease online)`);
    jwks = JSON.parse(readFileSync(jp, "utf8"));
  } catch (e) {
    console.log(`lease invalid: ${e instanceof UsageError ? e.message : "cached JWKS is not JSON"}`);
    return 2;
  }
  const r = await c.checkLease(state, jwks, Math.floor(Date.now() / 1000));
  if (!r.valid) {
    console.log(`lease invalid: ${r.reason}`);
    return 2;
  }
  console.log(`lease valid, expires ${r.expires}, tier ${r.tier}`);
  return 0;
}

async function signOut(c, statePath) {
  const state = readState(statePath);
  await c.signOut(realIo(statePath), state);
  rmSync(statePath, { force: true });
  console.log(`signed out; machine ${state.machine_id} freed its seat. State file deleted.`);
}

async function main(argv) {
  let parsed;
  try {
    parsed = parseArgs(argv);
  } catch (e) {
    console.error(`${e.message}\n\n${USAGE}`);
    return 1;
  }
  const { command, opts } = parsed;
  if (opts.help) {
    console.log(USAGE);
    return 0;
  }
  if (!command || !(command in KNOWN)) {
    console.error(command ? `unknown command: ${command}\n\n${USAGE}` : USAGE);
    return 1;
  }
  const unknown = Object.keys(opts).filter((k) => !KNOWN[command].includes(k));
  if (unknown.length) {
    console.error(`${command} does not take --${unknown[0]}\n\n${USAGE}`);
    return 1;
  }
  const statePath = opts.state ?? "./.device-client.json";
  try {
    const c = await loadTs("./lib/deviceClient.ts");
    if (command === "check") return await check(c, statePath);
    if (command === "sign-in") await signIn(c, opts, statePath);
    else if (command === "lease") await lease(c, statePath);
    else await signOut(c, statePath);
    return 0;
  } catch (e) {
    // ClientError messages are "<status> <error code>"; nothing secret is in them.
    console.error(`${command} failed: ${e instanceof Error ? e.message : String(e)}`);
    return 1;
  }
}

process.exitCode = await main(process.argv.slice(2));
