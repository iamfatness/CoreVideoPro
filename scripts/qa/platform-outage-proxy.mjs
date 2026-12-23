#!/usr/bin/env node
// Platform outage proxy (platform phase 2, Task 12; docs/qa/outputs-drill.md "-PlatformOutage", docs/reference/cvp-licence.md "QA tools").
//
// An HTTP CONNECT proxy with no dependencies, for COREVIDEO_PLATFORM_HTTP_PROXY (the app accepts only http://127.0.0.1:<port> or
// http://localhost:<port>). It tunnels only to manage.corevideo.io:443, so TLS stays end to end between the app and the platform:
// the proxy never sees a token, a proof or a lease. It listens on 127.0.0.1 only.
//
// Modes (switched with POST http://127.0.0.1:<port>/__mode, body {"mode":"<m>"} or the bare word):
//   pass   CONNECT manage.corevideo.io:443 is tunnelled.
//   hang   CONNECT is accepted and never answered, and nothing is dialled. A tunnel already open (the app's pooled connection)
//          goes silent: it stays open and forwards nothing more, either way.
//   reset  CONNECT gets its socket destroyed (TCP reset) with no answer. Open tunnels are reset too.
//   503    CONNECT is answered 503 Service Unavailable. Open tunnels are reset, so the app has to CONNECT again.
// Switching back to pass resets the tunnels left silent by hang, so the app connects afresh.
// Any other CONNECT target is answered 403 and never dialled; a plain (non-CONNECT) proxy request is answered 403.
// GET /__status answers {mode, connections}. Both control endpoints answer only a request whose Host is exactly
// 127.0.0.1:<port> and that carries no Origin header (403 otherwise), so a web page cannot switch the mode (DNS rebinding,
// cross-site POST).
// In pass mode an upstream that does not connect within 10 s gets the CONNECT answered 502 (outcome upstream-timeout).
//
// It logs one JSON line per event on stdout: {event:"listening", port, mode}, {event:"mode", mode} and
// {event:"connection", connections, mode, outcome}. Outcomes: tunnelled, hung, reset, 503, refused-target, upstream-error,
// upstream-timeout, client-gone (the client left before the upstream connected).
// It never logs or stores a byte from a tunnel, nor a refused target's name.
//
// Usage: node scripts/qa/platform-outage-proxy.mjs --port <n> --mode pass|hang|reset|503   (--port 0 picks a free port; the
// listening line names it).
import http from 'node:http';
import net from 'node:net';
import { pathToFileURL } from 'node:url';

export const PLATFORM_HOST = 'manage.corevideo.io';
export const PLATFORM_PORT = 443;
export const MODES = Object.freeze(['pass', 'hang', 'reset', '503']);

const FORBIDDEN = 'HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nConnection: close\r\n\r\n';
const UNAVAILABLE = 'HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n';
const BAD_GATEWAY = 'HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\nConnection: close\r\n\r\n';
const ESTABLISHED = 'HTTP/1.1 200 Connection Established\r\n\r\n';

function isPlatformTarget(target) {
  const match = /^([^:\s/]+):(\d{1,5})$/.exec(String(target ?? ''));
  return !!match && match[1].toLowerCase() === PLATFORM_HOST && Number(match[2]) === PLATFORM_PORT;
}

function reset(socket) {
  if (!socket || socket.destroyed) return;
  // resetAndDestroy on a socket that never connected waits for a connect that may never come, so that one is just destroyed.
  if (typeof socket.resetAndDestroy === 'function' && !socket.connecting && socket.remoteAddress) socket.resetAndDestroy();
  else socket.destroy();
}

function parseMode(body) {
  const text = String(body ?? '').trim();
  if (MODES.includes(text)) return text;
  try {
    const value = JSON.parse(text);
    return value && MODES.includes(value.mode) ? value.mode : null;
  } catch {
    return null;
  }
}

export const UPSTREAM_TIMEOUT_MS = 10_000;

export async function startOutageProxy({ port = 0, mode = 'pass', log = (event) => console.log(JSON.stringify(event)), connect = (p, h) => net.connect(p, h),
  upstreamTimeoutMs = UPSTREAM_TIMEOUT_MS } = {}) {
  if (!MODES.includes(mode)) throw new Error(`Unknown mode '${mode}': use ${MODES.join(', ')}`);
  let current = mode;
  let connections = 0;
  const tunnels = new Set();   // { client, upstream, silent }
  const held = new Set();      // CONNECT sockets accepted in hang mode, never answered

  const record = (outcome) => {
    connections += 1;
    log({ event: 'connection', connections, mode: current, outcome });
  };

  const dropTunnel = (tunnel) => {
    tunnels.delete(tunnel);
    reset(tunnel.client);
    reset(tunnel.upstream);
  };

  const applyMode = (next) => {
    current = next;
    if (next === 'hang') {
      for (const tunnel of tunnels) tunnel.silent = true;
    } else if (next === 'pass') {
      for (const tunnel of [...tunnels]) if (tunnel.silent) dropTunnel(tunnel);
      for (const socket of [...held]) { held.delete(socket); reset(socket); }
    } else {
      for (const tunnel of [...tunnels]) dropTunnel(tunnel);
      for (const socket of [...held]) { held.delete(socket); reset(socket); }
    }
    log({ event: 'mode', mode: next });
  };

  let listeningPort = 0;
  const server = http.createServer((req, res) => {
    const path = req.url ?? '';
    if ((path === '/__mode' || path === '/__status') && (req.headers.host !== `127.0.0.1:${listeningPort}` || req.headers.origin !== undefined)) {
      res.writeHead(403, { 'content-type': 'text/plain', connection: 'close' });
      res.end('forbidden');
      return;
    }
    if (req.method === 'POST' && path === '/__mode') {
      let body = '';
      req.setEncoding('utf8');
      req.on('data', (chunk) => { if (body.length < 1024) body += chunk; });
      req.on('end', () => {
        const next = parseMode(body);
        if (!next) {
          res.writeHead(400, { 'content-type': 'application/json' });
          res.end(JSON.stringify({ error: `mode must be one of ${MODES.join(', ')}` }));
          return;
        }
        applyMode(next);
        res.writeHead(200, { 'content-type': 'application/json' });
        res.end(JSON.stringify({ mode: next }));
      });
      return;
    }
    if (req.method === 'GET' && path === '/__status') {
      res.writeHead(200, { 'content-type': 'application/json' });
      res.end(JSON.stringify({ mode: current, connections }));
      return;
    }
    // Plain HTTP proxying (an absolute URI) or anything else: this proxy forwards nothing but the one tunnel.
    res.writeHead(403, { 'content-type': 'text/plain', connection: 'close' });
    res.end('forbidden');
  });

  server.on('connect', (req, client, head) => {
    client.on('error', () => {});
    if (!isPlatformTarget(req.url)) {
      record('refused-target');
      client.end(FORBIDDEN);
      return;
    }
    if (current === 'hang') {
      held.add(client);
      client.on('close', () => held.delete(client));
      client.on('data', () => {});   // read and discard; never answered
      record('hung');
      return;
    }
    if (current === 'reset') {
      record('reset');
      reset(client);
      return;
    }
    if (current === '503') {
      record('503');
      client.end(UNAVAILABLE);
      return;
    }
    const upstream = connect(PLATFORM_PORT, PLATFORM_HOST);
    const tunnel = { client, upstream, silent: false };
    let established = false;
    let failed = false;
    const fail = (outcome) => {
      if (established || failed) return;
      failed = true;
      clearTimeout(timer);
      record(outcome);
      if (!client.destroyed) client.end(BAD_GATEWAY);
      reset(upstream);
    };
    const timer = setTimeout(() => fail('upstream-timeout'), upstreamTimeoutMs);
    upstream.on('error', () => {
      fail('upstream-error');
      dropTunnel(tunnel);
    });
    upstream.on('connect', () => {
      if (failed) return;
      clearTimeout(timer);
      established = true;
      tunnels.add(tunnel);
      record('tunnelled');
      client.write(ESTABLISHED);
      if (head && head.length) upstream.write(head);
      // Forwarded chunk by chunk (never inspected, never kept), so hang can silence a live tunnel.
      client.on('data', (chunk) => { if (!tunnel.silent && !upstream.destroyed) upstream.write(chunk); });
      upstream.on('data', (chunk) => { if (!tunnel.silent && !client.destroyed) client.write(chunk); });
    });
    const close = () => { if (tunnels.has(tunnel)) dropTunnel(tunnel); };
    // The app gave up before the platform answered: no timeout to report, and nothing left to wait for. The server's sockets
    // are half-open, so the client's FIN arrives as 'end', not 'close'.
    const clientGone = () => {
      if (!established && !failed) {
        failed = true;
        clearTimeout(timer);
        record('client-gone');
        reset(upstream);
        reset(client);
      }
    };
    client.on('end', clientGone);
    client.on('close', () => { clientGone(); close(); });
    upstream.on('close', close);
  });

  await new Promise((resolve, reject) => {
    server.once('error', reject);
    server.listen(port, '127.0.0.1', () => { server.off('error', reject); resolve(); });
  });
  const address = server.address();
  listeningPort = address.port;
  log({ event: 'listening', port: address.port, mode: current });

  return {
    port: address.port,
    address: address.address,
    get mode() { return current; },
    get connections() { return connections; },
    close: () => new Promise((resolve) => {
      for (const tunnel of [...tunnels]) dropTunnel(tunnel);
      for (const socket of [...held]) { held.delete(socket); reset(socket); }
      server.closeAllConnections?.();
      server.close(() => resolve());
    }),
  };
}

function parseArgs(argv) {
  const options = { port: 0, mode: 'pass' };
  for (let i = 0; i < argv.length; i += 1) {
    const name = argv[i];
    const value = argv[i + 1];
    if (name === '--port') { options.port = Number(value); i += 1; }
    else if (name === '--mode') { options.mode = value; i += 1; }
    else throw new Error(`Unknown argument ${name}. Usage: platform-outage-proxy.mjs --port <n> --mode ${MODES.join('|')}`);
  }
  if (!Number.isInteger(options.port) || options.port < 0 || options.port > 65535) throw new Error('--port must be 0..65535');
  return options;
}

if (import.meta.url === pathToFileURL(process.argv[1] ?? '').href) {
  try {
    const proxy = await startOutageProxy(parseArgs(process.argv.slice(2)));
    const stop = () => proxy.close().then(() => process.exit(0));
    process.on('SIGINT', stop);
    process.on('SIGTERM', stop);
  } catch (error) {
    console.error(error.message);
    process.exit(2);
  }
}
