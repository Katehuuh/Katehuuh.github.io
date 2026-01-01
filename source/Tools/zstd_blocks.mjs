// Compresses a file block by block with zstd, for Tools/web_publish.py (--zstd): every block of --bs bytes becomes one independent
// zstd frame (the worker, Web/sw_ondemand.js, decodes a block on its own), a block that does not shrink is stored raw, and the
// stored sizes come back as JSON. Node 22.15 or later (node:zlib's zstd), no packages. Blocks are compressed on libuv's thread pool.
//
//   node zstd_blocks.mjs --src <file> --bs <bytes> [--level 19] [--shuffle 4] [--out <file>] [--threads 16]
//
//   --shuffle N  splits every block into N byte planes (all first bytes, all second bytes, ...) before compressing: the sign, the
//                exponent and the high mantissa bytes of float arrays then sit together (the worker puts them back). N = 0: as they are.
//   --out        the stored blocks, one after the other (a raw block as it is); without it only the sizes are measured
// Prints one line: {"sizes":[...stored size per block...],"total":<sum>,"raw":<file size>}
import fs from 'node:fs';
import zlib from 'node:zlib';
import { promisify } from 'node:util';

const args = {};
for (let i = 2; i < process.argv.length; i += 2) args[process.argv[i].replace(/^--/, '')] = process.argv[i + 1];
const src = args.src;
const bs = Number(args.bs || 1048576);
const level = Number(args.level || 19);
const shuffle = Number(args.shuffle || 0);
const out = args.out || '';
const threads = Number(args.threads || 16);
if (typeof zlib.zstdCompress !== 'function') { console.error('this node has no zstd in node:zlib (22.15 or later is needed)'); process.exit(3); }

// --decode-stdio 1: the read-back check of web_publish.py verify. Requests on stdin: <stored length u32><own length u32><shuffle u32>
// then the stored bytes; answers on stdout: <length u32> and the block's own bytes (length 0xFFFFFFFF: it did not decode to own bytes).
if (args['decode-stdio']) {
  let pending = Buffer.alloc(0);
  const put = (buf) => process.stdout.write(buf);
  const unplane = (planes, n) => {
    if (n < 2) return planes;
    const units = Math.floor(planes.length / n), o = Buffer.allocUnsafe(planes.length);
    for (let k = 0; k < n; k++) for (let i = 0, from = k * units, to = k; i < units; i++, from++, to += n) o[to] = planes[from];
    planes.copy(o, units * n, units * n);
    return o;
  };
  process.stdin.on('data', (chunk) => {
    pending = Buffer.concat([pending, chunk]);
    for (;;) {
      if (pending.length < 12) return;
      const stored = pending.readUInt32LE(0), own = pending.readUInt32LE(4), sh = pending.readUInt32LE(8);
      if (pending.length < 12 + stored) return;
      const bytes = pending.subarray(12, 12 + stored);
      pending = pending.subarray(12 + stored);
      let answer = null;
      try { answer = unplane(zlib.zstdDecompressSync(bytes), sh); } catch (e) { answer = null; }
      if (!answer || answer.length !== own) { const bad = Buffer.alloc(4); bad.writeUInt32LE(0xFFFFFFFF); put(bad); continue; }
      const head = Buffer.alloc(4); head.writeUInt32LE(answer.length);
      put(Buffer.concat([head, answer]));
    }
  });
  process.stdin.on('end', () => process.exit(0));
  await new Promise(() => {});
}
if (!src || !(bs > 0)) { console.error('usage: node zstd_blocks.mjs --src <file> --bs <bytes> [--level 19] [--shuffle 4] [--out <file>] [--threads 16]'); process.exit(2); }

process.env.UV_THREADPOOL_SIZE = String(threads);   // (read when the pool starts: the first async zlib call below)
const zstd = promisify(zlib.zstdCompress);
const C = zlib.constants;
// one-shot compression: the frame carries the block's size, and a window as big as the block needs
const wlog = Math.min(27, Math.max(10, Math.ceil(Math.log2(bs))));
const params = { [C.ZSTD_c_compressionLevel]: level, [C.ZSTD_c_windowLog]: wlog, [C.ZSTD_c_checksumFlag]: 0, [C.ZSTD_c_contentSizeFlag]: 1 };

function planes(block, n) {
  const m = Math.floor(block.length / n);
  const o = Buffer.allocUnsafe(block.length);
  for (let k = 0; k < n; k++) for (let i = 0, j = k; i < m; i++, j += n) o[k * m + i] = block[j];
  block.copy(o, m * n, m * n);
  return o;
}

const fd = fs.openSync(src, 'r');
const size = fs.fstatSync(fd).size;
const count = Math.ceil(size / bs);
const sizes = new Array(count);
const wfd = out ? fs.openSync(out, 'w') : -1;
let next = 0, written = 0;
const done = new Map();   // block index -> stored bytes, until it is its turn to be written
let total = 0;

async function one(i) {
  const raw = Buffer.allocUnsafe(Math.min(bs, size - i * bs));
  fs.readSync(fd, raw, 0, raw.length, i * bs);
  const input = shuffle > 1 ? planes(raw, shuffle) : raw;
  const z = await zstd(input, { params });
  return z.length < raw.length ? z : raw;
}
async function lane() {
  for (;;) {
    const i = next++;
    if (i >= count) return;
    const stored = await one(i);
    sizes[i] = stored.length;
    total += stored.length;
    if (wfd >= 0) {
      done.set(i, stored);
      while (done.has(written)) { const b = done.get(written); done.delete(written); fs.writeSync(wfd, b); written++; }
      // (a lane that runs far ahead of the writer waits: memory stays at a few blocks per lane)
      while (i - written > threads * 4) await new Promise((r) => setTimeout(r, 5));
    }
  }
}
await Promise.all(Array.from({ length: Math.min(threads, count) }, lane));
if (wfd >= 0) fs.closeSync(wfd);
fs.closeSync(fd);
process.stdout.write(JSON.stringify({ sizes, total, raw: size }) + '\n');
