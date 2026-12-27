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

let stdoutBuffer = "";
let stderrBuffer = "";
const pending = new Map();
let handshake;
let latestPreviewEvent;
let latestSharedTextureEvent;

const timeout = setTimeout(() => {
  fail(`${label} timed out waiting for stdio smoke response.`);
}, 20000);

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

  const response = await send({
    id: "native-smoke-1",
    type: "media-core-sync",
    elapsedMs: 1000,
    commands: [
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

  if (renderer === "software") {
    const preview = response.snapshot?.programFramePreview ?? (await waitForEvent(() => latestPreviewEvent))?.preview;
    if (!preview) {
      throw new Error(`${label} (software) did not provide program-frame-preview via snapshot or event.`);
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
    finish(`${label} program-frame-preview smoke ok (software, ${preview.width}x${preview.height})`);
  } else {
    const texture = response.snapshot?.programSharedTexture ?? (await waitForEvent(() => latestSharedTextureEvent))?.texture;
    if (!texture) {
      throw new Error(`${label} (${renderer}) did not provide program-shared-texture via snapshot or event.`);
    }
    if (!texture.sharedHandleHex && !texture.iosurfaceId) {
      throw new Error(`${label} (${renderer}) program shared texture has no handle.`);
    }
    if (!(texture.width > 0 && texture.height > 0)) {
      throw new Error(`${label} (${renderer}) program shared texture has no size.`);
    }
    finish(`${label} program-shared-texture smoke ok (${renderer}, ${texture.width}x${texture.height})`);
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

function waitForEvent(latest) {
  if (latest()) {
    return Promise.resolve(latest());
  }
  return new Promise((resolve) => {
    const startedAt = Date.now();
    const interval = setInterval(() => {
      if (latest() || Date.now() - startedAt > 5000) {
        clearInterval(interval);
        resolve(latest());
      }
    }, 25);
  });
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
