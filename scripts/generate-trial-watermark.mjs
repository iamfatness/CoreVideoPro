#!/usr/bin/env node
// Compiles the owner-approved trial watermark (platform phase 2, ruling 2) into
// the native core: native/resources/watermark/trial-watermark.png ->
// native/src/compositor/TrialWatermarkImage.generated.h.
//
// The PNG is final and is never altered here; this script only reads it. It
// accepts an 8-bit RGBA, non-interlaced PNG of at most 1024x512 with at least
// one pixel whose alpha is below 255, and writes the size, the SHA-256 of the
// PNG file and the pixels as premultiplied BGRA (each colour channel rounded
// half up from c * a / 255). No dependencies beyond Node's zlib and crypto.
//
//   node scripts/generate-trial-watermark.mjs          # write the header
//   node scripts/generate-trial-watermark.mjs --check  # exit 1 when the header is stale
import { createHash } from "node:crypto";
import { readFileSync, writeFileSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import zlib from "node:zlib";

export const WATERMARK_PNG_PATH = "native/resources/watermark/trial-watermark.png";
export const WATERMARK_HEADER_PATH = "native/src/compositor/TrialWatermarkImage.generated.h";
export const MAX_WIDTH = 1024;
export const MAX_HEIGHT = 512;

const PNG_SIGNATURE = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);

function paeth(a, b, c) {
  const p = a + b - c;
  const pa = Math.abs(p - a);
  const pb = Math.abs(p - b);
  const pc = Math.abs(p - c);
  if (pa <= pb && pa <= pc) return a;
  return pb <= pc ? b : c;
}

// Decodes and validates the watermark PNG. Returns { width, height, rgba } with
// straight (not premultiplied) 8-bit RGBA rows, top to bottom.
export function decodeWatermarkPng(buffer) {
  const png = Buffer.from(buffer);
  if (png.length < 8 || !png.subarray(0, 8).equals(PNG_SIGNATURE)) throw new Error("trial watermark: not a PNG (bad PNG signature)");
  let offset = 8;
  let header = null;
  const idat = [];
  let ended = false;
  while (offset < png.length) {
    if (offset + 12 > png.length) throw new Error("trial watermark: truncated PNG chunk");
    const length = png.readUInt32BE(offset);
    const type = png.toString("ascii", offset + 4, offset + 8);
    const end = offset + 12 + length;
    if (end > png.length) throw new Error(`trial watermark: truncated ${type} chunk`);
    const body = png.subarray(offset + 4, offset + 8 + length);
    const crc = png.readUInt32BE(offset + 8 + length);
    if ((zlib.crc32(body) >>> 0) !== crc) throw new Error(`trial watermark: ${type} chunk CRC mismatch`);
    const data = png.subarray(offset + 8, offset + 8 + length);
    if (type === "IHDR") {
      if (length !== 13) throw new Error("trial watermark: bad IHDR");
      header = {
        width: data.readUInt32BE(0),
        height: data.readUInt32BE(4),
        bitDepth: data[8],
        colorType: data[9],
        compression: data[10],
        filter: data[11],
        interlace: data[12],
      };
    } else if (type === "IDAT") {
      idat.push(data);
    } else if (type === "IEND") {
      ended = true;
      break;
    }
    offset = end;
  }
  if (!header) throw new Error("trial watermark: PNG has no IHDR");
  if (!ended) throw new Error("trial watermark: PNG has no IEND");
  const { width, height } = header;
  if (header.bitDepth !== 8 || header.colorType !== 6) {
    throw new Error(`trial watermark: must be 8-bit RGBA (got bit depth ${header.bitDepth}, colour type ${header.colorType})`);
  }
  if (header.compression !== 0 || header.filter !== 0) throw new Error("trial watermark: unknown PNG compression or filter method");
  if (header.interlace !== 0) throw new Error("trial watermark: must not be interlaced");
  if (width < 1 || height < 1 || width > MAX_WIDTH || height > MAX_HEIGHT) {
    throw new Error(`trial watermark: must be at most ${MAX_WIDTH}x${MAX_HEIGHT} (got ${width}x${height})`);
  }

  const raw = zlib.inflateSync(Buffer.concat(idat));
  const stride = width * 4;
  if (raw.length !== height * (stride + 1)) throw new Error("trial watermark: decompressed size does not match the image size");
  const rgba = new Uint8Array(height * stride);
  for (let y = 0; y < height; y += 1) {
    const filter = raw[y * (stride + 1)];
    const src = raw.subarray(y * (stride + 1) + 1, (y + 1) * (stride + 1));
    const row = y * stride;
    const up = row - stride;
    for (let i = 0; i < stride; i += 1) {
      const a = i >= 4 ? rgba[row + i - 4] : 0;
      const b = y > 0 ? rgba[up + i] : 0;
      const c = i >= 4 && y > 0 ? rgba[up + i - 4] : 0;
      let predicted;
      switch (filter) {
        case 0: predicted = 0; break;
        case 1: predicted = a; break;
        case 2: predicted = b; break;
        case 3: predicted = (a + b) >> 1; break;
        case 4: predicted = paeth(a, b, c); break;
        default: throw new Error(`trial watermark: unknown PNG row filter ${filter} on row ${y}`);
      }
      rgba[row + i] = (src[i] + predicted) & 0xff;
    }
  }

  let translucent = false;
  for (let i = 3; i < rgba.length && !translucent; i += 4) translucent = rgba[i] < 255;
  if (!translucent) throw new Error("trial watermark: needs transparency (at least one pixel with alpha below 255)");
  return { width, height, rgba };
}

// Straight RGBA -> premultiplied BGRA, each colour round-half-up(c * a / 255).
export function premultipliedBgra({ width, height, rgba }) {
  const out = new Uint8Array(width * height * 4);
  for (let i = 0; i < out.length; i += 4) {
    const a = rgba[i + 3];
    const mul = (c) => Math.floor((2 * c * a + 255) / 510);
    out[i] = mul(rgba[i + 2]);
    out[i + 1] = mul(rgba[i + 1]);
    out[i + 2] = mul(rgba[i]);
    out[i + 3] = a;
  }
  return out;
}

// The whole header text (LF line endings) for the given PNG bytes.
export function renderWatermarkHeader(pngBytes) {
  const image = decodeWatermarkPng(pngBytes);
  const bgra = premultipliedBgra(image);
  const sha256 = createHash("sha256").update(Buffer.from(pngBytes)).digest("hex");
  const lines = [];
  const perLine = 32;
  for (let i = 0; i < bgra.length; i += perLine) {
    lines.push(`    ${Array.from(bgra.subarray(i, i + perLine)).join(",")},`);
  }
  return [
    "// GENERATED by scripts/generate-trial-watermark.mjs from",
    `// ${WATERMARK_PNG_PATH}. Do not edit: run`,
    "// `node scripts/generate-trial-watermark.mjs` after the owner approves a new image.",
    "//",
    "// The owner-approved trial watermark as premultiplied BGRA, rows top to bottom.",
    "// Included only by compositor/OutputWatermark.cpp (and its test): everything else",
    "// reads compositor::trialWatermarkImage().",
    "#pragma once",
    "",
    "#include <cstdint>",
    "",
    "namespace corevideo::compositor {",
    "",
    `inline constexpr int kTrialWatermarkWidth = ${image.width};`,
    `inline constexpr int kTrialWatermarkHeight = ${image.height};`,
    `inline constexpr char kTrialWatermarkSha256[] = "${sha256}";`,
    `inline constexpr std::uint8_t kTrialWatermarkBgraPremultiplied[${bgra.length}] = {`,
    ...lines,
    "};",
    "",
    "}  // namespace corevideo::compositor",
    "",
  ].join("\n");
}

function main(argv) {
  const repoRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
  const pngPath = path.join(repoRoot, WATERMARK_PNG_PATH);
  const headerPath = path.join(repoRoot, WATERMARK_HEADER_PATH);
  const header = renderWatermarkHeader(readFileSync(pngPath));
  if (argv.includes("--check")) {
    let current = "";
    try {
      current = readFileSync(headerPath, "utf8").replace(/\r\n/g, "\n");
    } catch {
      current = "";
    }
    if (current !== header) {
      console.error(`[trial-watermark] ${WATERMARK_HEADER_PATH} is stale; run node scripts/generate-trial-watermark.mjs`);
      return 1;
    }
    console.log(`[trial-watermark] ${WATERMARK_HEADER_PATH} matches ${WATERMARK_PNG_PATH}`);
    return 0;
  }
  writeFileSync(headerPath, header);
  console.log(`[trial-watermark] wrote ${WATERMARK_HEADER_PATH}`);
  return 0;
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  process.exitCode = main(process.argv.slice(2));
}
