import { spawn } from "node:child_process";
import { mkdirSync, mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";

const [, , label, runner, ...runnerArgs] = process.argv;

if (!label || !runner) {
  console.error("usage: node scripts/native-stdio-smoke.mjs <label> <runner> [...args]");
  process.exit(2);
}

// The core writes preferences, roster and browser profiles under LOCALAPPDATA.
// A smoke must never touch the operator's real profile (a probe once wrote the
// owner's EBWebView), so the child gets its own throwaway one.
const profile = mkdtempSync(join(tmpdir(), "corevideo-stdio-smoke-"));
const appData = join(profile, "LocalAppData", "CoreVideoPro");
for (const dir of [appData, join(profile, "RoamingAppData"), join(profile, "temp"), join(profile, "vcam-shm")]) {
  mkdirSync(dir, { recursive: true });
}
const child = spawn(runner, runnerArgs, {
  stdio: ["pipe", "pipe", "pipe"],
  env: {
    ...process.env,
    LOCALAPPDATA: join(profile, "LocalAppData"),
    APPDATA: join(profile, "RoamingAppData"),
    TEMP: join(profile, "temp"),
    TMP: join(profile, "temp"),
    COREVIDEO_APP_DATA_DIR: appData,
    COREVIDEO_OUTPUT_PREFS_DIR: appData,
    COREVIDEO_SHOW_INPUT_ROSTER_DIR: appData,
    COREVIDEO_MEDIA_BIN_DIR: join(appData, "media"),
    COREVIDEO_BROWSER_PROFILE_DIR: join(appData, "browser-host"),
    COREVIDEO_SOURCES_WORKSPACE_PREFS_PATH: join(appData, "sources-workspace.json"),
    COREVIDEO_STUDIO_LAYOUT_PREFS_PATH: join(appData, "studio-layout.json"),
    COREVIDEO_GRAPHICS_DOCUMENT_PATH: join(appData, "graphics", "default.json"),
    COREVIDEO_GRAPHICS_ASSET_ROOT: join(appData, "graphics", "assets"),
    COREVIDEO_VCAM_SHM_DIR: join(profile, "vcam-shm"),
  },
});

// #1660: the smoke judges Program's delivery CONTRACT, not render speed. A
// hosted CI runner has no GPU driver, so the production core's d3d11 compositor
// runs on WARP (the "Microsoft Basic Render Driver"), a CPU rasterizer. At the
// default 1920x1080 canvas a WARP frame took 40-90 ms of GPU completion, longer
// than the Program buffer's window, so every slot missed, nothing was delivered
// and no shared texture was ever published. A 640x360 canvas is a ninth of the
// pixels; the contract (a shared texture at the canvas size) is the same.
const canvas = { width: 640, height: 360, fps: 30 };
// Wait for Program by condition, never a fixed window. A GPU delivers within a
// second; the ceiling only bounds a broken contract.
const programWaitCeilingMs = 60000;

let stdoutBuffer = "";
let stderrBuffer = "";
const pending = new Map();
let handshake;
let latestPreviewEvent;
let latestSharedTextureEvent;
let latestSnapshot;

const timeout = setTimeout(() => {
  fail(`${label} timed out waiting for stdio smoke response.`);
}, programWaitCeilingMs + 30000);

child.stdout.on("data", (chunk) => {
  stdoutBuffer += chunk.toString("utf8");
  let newlineIndex;
  while ((newlineIndex = stdoutBuffer.indexOf("\n")) >= 0) {
    const line = stdoutBuffer.slice(0, newlineIndex).trim();
    stdoutBuffer = stdoutBuffer.slice(newlineIndex + 1);
    if (line) {
      onLine(line);
    }
  }
});

child.stderr.on("data", (chunk) => {
  stderrBuffer += chunk.toString("utf8");
});

child.once("exit", (code) => {
  if (pending.size > 0) {
    fail(`${label} exited before stdio smoke completed (code ${code ?? "unknown"}).`);
  }
});

try {
  child.stdin.write(`${JSON.stringify({ id: "native-smoke-handshake", type: "handshake" })}\n`);
  handshake = await waitForHandshake();
  if (handshake.ok !== true) {
    throw new Error(`${label} handshake failed.`);
  }
  // #1648: Program reaches the shell by a different contract per compositor.
  // The software compositor publishes a small base64 BGRA thumbnail
  // (program-frame-preview). A GPU compositor publishes Program as a shared
  // texture (program-shared-texture) and, by design since #870, makes no CPU
  // thumbnail on its display ticks. Judge the contract of the renderer that runs.
  const renderer = typeof handshake.profile?.renderer === "string" ? handshake.profile.renderer : "";
  if (!renderer) {
    throw new Error(`${label} handshake did not name its renderer.`);
  }
  // #1660: a GPU compositor names the adapter it renders on. A software adapter
  // (WARP) keeps the d3d11 contract and is judged by it; it is only slower, and
  // the log says so out loud so a slow run is never mistaken for a GPU result.
  const adapter = handshake.profile?.rendererAdapter;
  const adapterText = adapter?.name ? `, adapter "${adapter.name}"${adapter.software ? " (software rasterizer)" : ""}` : "";
  console.log(`[test-native] ${label} renderer=${renderer}${adapterText}, canvas ${canvas.width}x${canvas.height}@${canvas.fps}`);
  if (adapter?.software) {
    const note = `${label}: ${renderer} runs on ${adapter.name}, a software rasterizer (no GPU driver). ` +
      "The shared-texture contract is still asserted, at a light canvas, with a 60 s ceiling.";
    console.log(`[test-native] NOTE ${note}`);
    if (process.env.GITHUB_ACTIONS === "true") {
      console.log(`::notice title=Real core stdio smoke on a software adapter::${note}`);
    }
  }

  const response = await send({
    id: "native-smoke-1",
    type: "media-core-sync",
    elapsedMs: 1000,
    commands: [
      {
        type: "set-output-profile",
        width: canvas.width,
        height: canvas.height,
        fps: canvas.fps,
      },
      {
        type: "load-scene-graph",
        sceneId: "preview-test",
        routes: [
          {
            routeId: "program",
            mode: "fixed",
            audioRole: "mix",
            participantId: "speaker-1",
          },
        ],
      },
      {
        type: "start-program-output",
        destinations: ["recording"],
        isoParticipantIds: [],
      },
    ],
  });
  latestSnapshot = response.snapshot;

  if (renderer === "software") {
    const { found: preview, waitedMs } = await waitForProgram(
      () => latestSnapshot?.programFramePreview ?? latestPreviewEvent?.preview);
    if (!preview) {
      throw new Error(`${label} (software) did not provide program-frame-preview via snapshot or event within ${waitedMs} ms.`);
    }
    if (preview.pixelFormat !== "bgra") {
      throw new Error(`${label} preview pixelFormat must be bgra.`);
    }
    if (!preview.bgraBase64) {
      throw new Error(`${label} preview bgraBase64 must be non-empty.`);
    }
    if (preview.width > 320 || preview.height > 180) {
      throw new Error(`${label} preview exceeds 320x180 downscale cap.`);
    }
    finish(`${label} program-frame-preview smoke ok (software, ${preview.width}x${preview.height}, ${waitedMs} ms)`);
  } else {
    // Program is delivered at the canvas asked for. A texture of another size
    // (the 1080p default before set-output-profile took effect) is not the
    // answer, so keep waiting for the right one.
    const atCanvas = (texture) =>
      texture && (texture.sharedHandleHex || texture.iosurfaceId) &&
      texture.width === canvas.width && texture.height === canvas.height ? texture : undefined;
    const { found: texture, waitedMs } = await waitForProgram(
      () => atCanvas(latestSharedTextureEvent?.texture) ?? atCanvas(latestSnapshot?.programSharedTexture));
    if (!texture) {
      const seen = latestSharedTextureEvent?.texture ?? latestSnapshot?.programSharedTexture;
      const misses = (stderrBuffer.match(/\[program-buffer-miss\]/g) ?? []).length;
      throw new Error(
        `${label} (${renderer}${adapterText}) did not provide a ${canvas.width}x${canvas.height} program-shared-texture ` +
        `via snapshot or event within ${waitedMs} ms. Last texture seen: ` +
        `${seen ? `${seen.width}x${seen.height} handle=${seen.sharedHandleHex ?? seen.iosurfaceId ?? "none"}` : "none"}; ` +
        `program-buffer-miss lines: ${misses}.`);
    }
    finish(`${label} program-shared-texture smoke ok (${renderer}${adapterText}, ${texture.width}x${texture.height}, ${waitedMs} ms)`);
  }
} catch (error) {
  fail(error instanceof Error ? error.message : String(error));
}

function onLine(line) {
  let message;
  try {
    message = JSON.parse(line);
  } catch {
    return;
  }

  if (message.ok === false) {
    fail(`${label} returned protocol error: ${message.error?.message ?? "unknown error"}`);
  }

  if (message.type === "handshake" && message.ok === true) {
    handshake = message;
  }
  if (message.type === "program-frame-preview") {
    latestPreviewEvent = message;
  }
  if (message.type === "program-shared-texture") {
    latestSharedTextureEvent = message;
  }

  if (typeof message.id === "string") {
    const resolver = pending.get(message.id);
    if (resolver) {
      pending.delete(message.id);
      resolver(message);
    }
  }
}

function waitForHandshake() {
  if (handshake) {
    return Promise.resolve(handshake);
  }
  return new Promise((resolve) => {
    const interval = setInterval(() => {
      if (handshake) {
        clearInterval(interval);
        resolve(handshake);
      }
    }, 25);
  });
}

// Resolves with the first value check() returns, or undefined at the ceiling.
// Two channels carry Program: its event (the resource pump) and the session
// snapshot, polled here so a busy pump can never hide a delivered frame.
async function waitForProgram(check) {
  const startedAt = Date.now();
  let polls = 0;
  let polling = false;
  for (;;) {
    const found = check();
    const waitedMs = Date.now() - startedAt;
    if (found || waitedMs > programWaitCeilingMs) {
      return { found, waitedMs };
    }
    if (!polling) {
      polling = true;
      send({ id: `native-smoke-snapshot-${++polls}`, type: "snapshot" }).then((message) => {
        if (message?.snapshot) latestSnapshot = message.snapshot;
        setTimeout(() => {
          polling = false;
        }, 250);
      });
    }
    await new Promise((resolve) => setTimeout(resolve, 25));
  }
}

function send(request) {
  return new Promise((resolve) => {
    pending.set(request.id, resolve);
    child.stdin.write(`${JSON.stringify(request)}\n`);
  });
}

function finish(message) {
  clearTimeout(timeout);
  cleanup();
  console.log(`[test-native] ${message}`);
}

function fail(message) {
  clearTimeout(timeout);
  cleanup();
  if (stderrBuffer.trim()) {
    console.error(stderrBuffer.trim());
  }
  console.error(message);
  process.exit(1);
}

function cleanup() {
  pending.clear();
  if (!child.killed) {
    child.kill();
  }
  // The child may still hold files for a moment after kill; a leftover temp
  // profile is harmless, a failed smoke over it is not.
  child.once("exit", () => {
    try {
      rmSync(profile, { recursive: true, force: true });
    } catch {
      // best effort
    }
  });
}
