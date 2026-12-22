// Small real files for the tests: a picture, a sound and a 3D model, made here so none is kept in the repository
import { deflateSync } from 'node:zlib';

function crc(b: Uint8Array): number {
  let c = ~0;
  for (const x of b) {
    c ^= x;
    for (let k = 0; k < 8; k++) c = (c >>> 1) ^ (c & 1 ? 0xedb88320 : 0);
  }
  return ~c >>> 0;
}

function png(w: number, h: number, at: (x: number, y: number) => [number, number, number]): Buffer {
  const raw = Buffer.alloc(h * (1 + w * 3));
  for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) raw.set(at(x / w, y / h).map((v) => Math.max(0, Math.min(255, v))), y * (1 + w * 3) + 1 + x * 3);
  const part = (type: string, data: Buffer) => {
    const body = Buffer.concat([Buffer.from(type), data]);
    const out = Buffer.alloc(body.length + 8);
    out.writeUInt32BE(data.length, 0);
    body.copy(out, 4);
    out.writeUInt32BE(crc(body), body.length + 4);
    return out;
  };
  const head = Buffer.alloc(13);
  head.writeUInt32BE(w, 0);
  head.writeUInt32BE(h, 4);
  head.set([8, 2, 0, 0, 0], 8);
  return Buffer.concat([Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), part('IHDR', head), part('IDAT', deflateSync(raw)), part('IEND', Buffer.alloc(0))]);
}

/** hills under a low sun; `t` (0 to 1) moves the sun, and the figure on the hill */
export function picture(t = 0.5, w = 640, h = 360): Buffer {
  const hill = (x: number, k: number) => 0.62 + 0.1 * k + 0.07 * Math.sin(x * 7 + k * 2.1) + 0.03 * Math.sin(x * 17 + k);
  return png(w, h, (x, y) => {
    const px = 0.15 + t * 0.6;
    if (Math.hypot((x - px) * (w / h), y - (hill(px, 0) - 0.045)) < 0.035) return [236, 96, 52];
    for (const k of [2, 1, 0]) if (y > hill(x, k)) return [34 + (2 - k) * 14, 48 + (2 - k) * 22, 62 + (2 - k) * 20];
    const sun = Math.hypot((x - 0.2 - t * 0.6) * (w / h), y - 0.42);
    if (sun < 0.09) return [255, 226, 176];
    return [70 + 150 * y + 40 / (1 + sun * 6), 74 + 90 * y + 20 / (1 + sun * 6), 120 + 10 * y];
  });
}

/** half a second of a falling note */
export function sound(): Buffer {
  const rate = 22050;
  const n = rate / 2;
  const b = Buffer.alloc(44 + n * 2);
  b.write('RIFF', 0);
  b.writeUInt32LE(36 + n * 2, 4);
  b.write('WAVEfmt ', 8);
  b.writeUInt32LE(16, 16);
  b.writeUInt16LE(1, 20);
  b.writeUInt16LE(1, 22);
  b.writeUInt32LE(rate, 24);
  b.writeUInt32LE(rate * 2, 28);
  b.writeUInt16LE(2, 32);
  b.writeUInt16LE(16, 34);
  b.write('data', 36);
  b.writeUInt32LE(n * 2, 40);
  for (let i = 0; i < n; i++) b.writeInt16LE(Math.round(9000 * Math.sin((2 * Math.PI * (520 - (i / n) * 240) * i) / rate) * (1 - i / n)), 44 + i * 2);
  return b;
}

/** a faceted gem as binary glTF: 24 triangles, one material */
export function model(): Buffer {
  const pos: number[] = [];
  const nor: number[] = [];
  const ring = (r: number, y: number, i: number): number[] => [r * Math.cos((i * Math.PI) / 4), y, r * Math.sin((i * Math.PI) / 4)];
  const tri = (a: number[], b: number[], c: number[]) => {
    const u = b.map((v, i) => v - a[i]);
    const v = c.map((x, i) => x - a[i]);
    const n = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]];
    const l = Math.hypot(...n);
    for (const p of [a, b, c]) pos.push(...p), nor.push(...n.map((x) => x / l));
  };
  for (let i = 0; i < 8; i++) {
    tri([0, -1, 0], ring(0.8, 0.2, i), ring(0.8, 0.2, i + 1));
    tri(ring(0.8, 0.2, i + 1), ring(0.8, 0.2, i), ring(0.45, 0.6, i + 0.5));
    tri([0, 0.6, 0], ring(0.45, 0.6, i + 0.5), ring(0.45, 0.6, i - 0.5));
  }
  const bin = Buffer.concat([Buffer.from(new Float32Array(pos).buffer), Buffer.from(new Float32Array(nor).buffer)]);
  const half = bin.length / 2;
  const doc = {
    asset: { version: '2.0' },
    scene: 0,
    scenes: [{ nodes: [0] }],
    nodes: [{ mesh: 0 }],
    meshes: [{ primitives: [{ attributes: { POSITION: 0, NORMAL: 1 }, material: 0 }] }],
    materials: [{ doubleSided: true, pbrMetallicRoughness: { baseColorFactor: [0.16, 0.5, 0.42, 1], metallicFactor: 0.2, roughnessFactor: 0.22 } }],
    accessors: [0, 1].map((v) => ({ bufferView: v, componentType: 5126, count: pos.length / 3, type: 'VEC3', ...(v ? {} : { min: [-0.8, -1, -0.8], max: [0.8, 0.6, 0.8] }) })),
    bufferViews: [0, 1].map((v) => ({ buffer: 0, byteOffset: v * half, byteLength: half })),
    buffers: [{ byteLength: bin.length }],
  };
  let json = JSON.stringify(doc);
  json += ' '.repeat((4 - (json.length % 4)) % 4);
  const out = Buffer.alloc(12 + 8 + json.length + 8 + bin.length);
  out.write('glTF', 0);
  out.writeUInt32LE(2, 4);
  out.writeUInt32LE(out.length, 8);
  out.writeUInt32LE(json.length, 12);
  out.write('JSON', 16);
  out.write(json, 20);
  const at = 20 + json.length;
  out.writeUInt32LE(bin.length, at);
  out.write('BIN\0', at + 4);
  bin.copy(out, at + 8);
  return out;
}
