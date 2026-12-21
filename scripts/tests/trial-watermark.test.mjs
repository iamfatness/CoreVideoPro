// The trial watermark is ONE owner-approved image (platform phase 2, ruling 2),
// compiled into the core as native/src/compositor/TrialWatermarkImage.generated.h.
// These tests regenerate the header from the PNG and require it to match the
// checked-in file byte for byte (line endings aside), and pin the PNG rules the
// generator enforces.
import { test } from "node:test";
import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { readFileSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import zlib from "node:zlib";

import {
  decodeWatermarkPng,
  premultipliedBgra,
  renderWatermarkHeader,
  WATERMARK_HEADER_PATH,
  WATERMARK_PNG_PATH,
} from "../generate-trial-watermark.mjs";

const repoRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "..");
const pngBytes = readFileSync(path.join(repoRoot, WATERMARK_PNG_PATH));

function chunk(type, data) {
  const body = Buffer.concat([Buffer.from(type, "ascii"), data]);
  const length = Buffer.alloc(4);
  length.writeUInt32BE(data.length);
  const crc = Buffer.alloc(4);
  crc.writeUInt32BE(zlib.crc32(body) >>> 0);
  return Buffer.concat([length, body, crc]);
}

// A tiny PNG with filter 0 rows. `pixel(x, y)` returns the channel values for one pixel.
function makePng({ width, height, bitDepth = 8, colorType = 6, interlace = 0, pixel }) {
  const channels = colorType === 6 ? 4 : colorType === 2 ? 3 : 1;
  const bytesPerSample = bitDepth / 8;
  const rows = [];
  for (let y = 0; y < height; y += 1) {
    const row = Buffer.alloc(1 + width * channels * bytesPerSample);
    for (let x = 0; x < width; x += 1) {
      const values = pixel(x, y);
      for (let c = 0; c < channels; c += 1) {
        if (bytesPerSample === 2) row.writeUInt16BE(values[c] * 257, 1 + (x * channels + c) * 2);
        else row[1 + x * channels + c] = values[c];
      }
    }
    rows.push(row);
  }
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(width, 0);
  ihdr.writeUInt32BE(height, 4);
  ihdr[8] = bitDepth;
  ihdr[9] = colorType;
  ihdr[10] = 0;
  ihdr[11] = 0;
  ihdr[12] = interlace;
  return Buffer.concat([
    Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]),
    chunk("IHDR", ihdr),
    chunk("IDAT", zlib.deflateSync(Buffer.concat(rows))),
    chunk("IEND", Buffer.alloc(0)),
  ]);
}

const halfAlpha = () => [200, 100, 50, 128];

// The owner-approved PNG's SHA-256, pinned here independently of the generated
// header: replacing the PNG and regenerating the header must still fail this gate.
const APPROVED_PNG_SHA256 = "a9f4a2b50a5cce2258d46722787e285386a6544870e9da9ba704c31b7212c341";

test("the approved PNG is the owner-approved file, and the checked-in header names that hash", () => {
  assert.equal(createHash("sha256").update(pngBytes).digest("hex"), APPROVED_PNG_SHA256);
  const header = readFileSync(path.join(repoRoot, WATERMARK_HEADER_PATH), "utf8");
  assert.match(header, new RegExp(`kTrialWatermarkSha256\\[\\] = "${APPROVED_PNG_SHA256}"`));
});

test("the checked-in header is exactly what the generator writes from the approved PNG", () => {
  const expected = renderWatermarkHeader(pngBytes);
  const actual = readFileSync(path.join(repoRoot, WATERMARK_HEADER_PATH), "utf8");
  // Compare with LF line endings: a CRLF checkout must not fail the gate, but every byte value must match.
  assert.ok(actual.replace(/\r\n/g, "\n") === expected, "TrialWatermarkImage.generated.h is stale: run node scripts/generate-trial-watermark.mjs");
});

test("the approved PNG is 590x156 RGBA with transparency, and the header names its SHA-256", () => {
  const image = decodeWatermarkPng(pngBytes);
  assert.equal(image.width, 590);
  assert.equal(image.height, 156);
  const header = renderWatermarkHeader(pngBytes);
  const sha = createHash("sha256").update(pngBytes).digest("hex");
  assert.match(header, new RegExp(`kTrialWatermarkSha256\\[\\] = "${sha}"`));
  assert.match(header, /kTrialWatermarkWidth = 590;/);
  assert.match(header, /kTrialWatermarkHeight = 156;/);
});

test("premultiplies straight RGBA into BGRA, rounding half up, colour never above alpha", () => {
  const out = premultipliedBgra({ width: 3, height: 1, rgba: Uint8Array.from([
    200, 100, 50, 128, // half alpha
    255, 255, 255, 0,  // fully transparent: all zero
    10, 20, 30, 255,   // opaque: unchanged, swizzled
  ]) });
  // 200*128/255 = 100.39 -> 100, 100*128/255 = 50.2 -> 50, 50*128/255 = 25.1 -> 25
  assert.deepEqual([...out], [25, 50, 100, 128, 0, 0, 0, 0, 30, 20, 10, 255]);
  // 1*128/255 = 0.502 rounds half up to 1; 255*1/255 = 1
  assert.deepEqual([...premultipliedBgra({ width: 1, height: 1, rgba: Uint8Array.from([1, 255, 0, 128]) })].slice(0, 3), [0, 128, 1]);
  const image = decodeWatermarkPng(pngBytes);
  const bgra = premultipliedBgra(image);
  for (let i = 0; i < bgra.length; i += 4) {
    assert.ok(bgra[i] <= bgra[i + 3] && bgra[i + 1] <= bgra[i + 3] && bgra[i + 2] <= bgra[i + 3], `pixel ${i / 4}`);
  }
});

test("decodes every PNG row filter", () => {
  // Five rows, each written with a different filter type, must decode to the same pixels.
  const width = 4;
  const height = 5;
  const raw = [];
  for (let y = 0; y < height; y += 1) for (let x = 0; x < width; x += 1) raw.push([x * 40 + y, y * 30 + 7, 255 - x * 9, 64 + x + y]);
  const at = (x, y) => (x < 0 || y < 0 ? [0, 0, 0, 0] : raw[y * width + x]);
  const paeth = (a, b, c) => {
    const p = a + b - c;
    const pa = Math.abs(p - a);
    const pb = Math.abs(p - b);
    const pc = Math.abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
  };
  const rows = [];
  for (let y = 0; y < height; y += 1) {
    const filter = y;
    const row = Buffer.alloc(1 + width * 4);
    row[0] = filter;
    for (let x = 0; x < width; x += 1) {
      for (let c = 0; c < 4; c += 1) {
        const v = at(x, y)[c];
        const a = at(x - 1, y)[c];
        const b = at(x, y - 1)[c];
        const d = at(x - 1, y - 1)[c];
        const predicted = [0, a, b, Math.floor((a + b) / 2), paeth(a, b, d)][filter];
        row[1 + x * 4 + c] = (v - predicted) & 0xff;
      }
    }
    rows.push(row);
  }
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(width, 0);
  ihdr.writeUInt32BE(height, 4);
  ihdr[8] = 8;
  ihdr[9] = 6;
  const png = Buffer.concat([
    Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]),
    chunk("IHDR", ihdr),
    chunk("IDAT", zlib.deflateSync(Buffer.concat(rows))),
    chunk("IEND", Buffer.alloc(0)),
  ]);
  const image = decodeWatermarkPng(png);
  assert.deepEqual([...image.rgba], raw.flat());
});

test("accepts a small 8-bit RGBA PNG with one translucent pixel", () => {
  const image = decodeWatermarkPng(makePng({ width: 2, height: 2, pixel: (x) => (x === 0 ? [1, 2, 3, 255] : [4, 5, 6, 254]) }));
  assert.deepEqual([...image.rgba], [1, 2, 3, 255, 4, 5, 6, 254, 1, 2, 3, 255, 4, 5, 6, 254]);
});

test("refuses anything but 8-bit, non-interlaced RGBA up to 1024x512 with some transparency", () => {
  assert.throws(() => decodeWatermarkPng(makePng({ width: 2, height: 2, colorType: 2, pixel: () => [1, 2, 3] })), /8-bit RGBA/);
  assert.throws(() => decodeWatermarkPng(makePng({ width: 2, height: 2, bitDepth: 16, pixel: halfAlpha })), /8-bit RGBA/);
  assert.throws(() => decodeWatermarkPng(makePng({ width: 2, height: 2, interlace: 1, pixel: halfAlpha })), /interlaced/);
  assert.throws(() => decodeWatermarkPng(makePng({ width: 1025, height: 1, pixel: halfAlpha })), /1024x512/);
  assert.throws(() => decodeWatermarkPng(makePng({ width: 1, height: 513, pixel: halfAlpha })), /1024x512/);
  assert.throws(() => decodeWatermarkPng(makePng({ width: 2, height: 2, pixel: () => [9, 9, 9, 255] })), /transparen/);
  assert.throws(() => decodeWatermarkPng(Buffer.from("not a png")), /PNG signature/);
  const corrupt = Buffer.from(makePng({ width: 2, height: 2, pixel: halfAlpha }));
  corrupt[corrupt.length - 20] ^= 0xff; // inside the IDAT payload or its CRC
  assert.throws(() => decodeWatermarkPng(corrupt), /CRC|inflate|incorrect|invalid/i);
});
