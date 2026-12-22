// Serves whep-measure.html on 127.0.0.1 and writes each phase's posted result
// to <resultsDir>/<phase>.json (docs/reference/remote-video-whip.md).
// Usage: node measure-server.mjs <resultsDir> [port]
import http from "node:http";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const resultsDir = process.argv[2] || ".";
const port = Number(process.argv[3] || 8899);
fs.mkdirSync(resultsDir, { recursive: true });
const safe = (s) => String(s || "unknown").replace(/[^A-Za-z0-9_.-]/g, "_");

http.createServer((req, res) => {
  const url = new URL(req.url, "http://127.0.0.1");
  if (req.method === "GET" && url.pathname === "/whep-measure.html") {
    res.writeHead(200, { "Content-Type": "text/html" });
    res.end(fs.readFileSync(path.join(here, "whep-measure.html")));
    return;
  }
  if (req.method === "POST") {
    let body = "";
    req.on("data", (c) => { body += c; if (body.length > 64 * 1024 * 1024) req.destroy(); });
    req.on("end", () => {
      const phase = safe(url.searchParams.get("phase"));
      if (url.pathname === "/result") {
        fs.writeFileSync(path.join(resultsDir, phase + ".json"), body);
        console.log(`[measure] result ${phase} (${body.length} bytes)`);
      } else {
        fs.appendFileSync(path.join(resultsDir, phase + ".log"), `${url.pathname} ${body}\n`);
        console.log(`[measure] ${url.pathname} ${phase} ${body.slice(0, 200)}`);
      }
      res.writeHead(204);
      res.end();
    });
    return;
  }
  res.writeHead(404);
  res.end();
}).listen(port, "127.0.0.1", () => console.log(`[measure] listening on 127.0.0.1:${port}, results -> ${resultsDir}`));
