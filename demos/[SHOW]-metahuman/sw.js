// sw_ondemand.js: an on-demand data worker for a UE 5.9 Wasm stage (project-owned; web_publish.py installs it as the stage's sw.js).
//
// The stock worker (Engine/Platforms/Wasm/Build/Template/sw.js) loads every game file whole: the start-up containers at the
// page's 'prefetch', the later ones at 'prefetch-late' (or 20 s after the boot containers), and any other file at its first read.
// This worker loads nothing the page or the engine has not asked for. Every listed file is read as fixed-size blocks: a read
// fetches only the blocks it covers that this browser does not hold yet, keeps each block (in memory, or in Cache Storage when the
// visitor chose to keep the data: "Storage" below), and answers from them. A file may be stored compressed (raw deflate or zstd per block), split over several data files of at most the host's file limit
// (parts), or packed with other files into one data file (packs); ondemand.json (written by Tools/web_publish.py) maps every
// file's blocks onto byte ranges of those data files, which may live on another origin (a host pinned by commit sha).
//
// Page contract kept (PageContract.md, "The data cache"): served as sw.js beside the page (the engine's IO worker counts a fetch
// against its stall clock only once its headers came when the page's controller is that sw.js, WasmIoWorker.cpp), 'bind',
// 'claim', the isolation fallback (sw.js?isolate=1), 'log', 'progress', 'file-problem', 'storage-low' and 'sw-off' messages,
// HEAD answered from the list, 206 answers with Content-Range for range reads, 416 past the end, the <scope>/__sw report.
// Not kept (on purpose): 'prefetch', 'prefetch-tier', 'prefetch-late' and 'prefetch-file' start nothing; no whole-file load;
// no HTTP cache copy of the module (a module assembled from blocks has no single HTTP cache entry); no sha1 of whole files
// (each block carries a CRC-32 instead, checked before it is stored or used).
'use strict';

const OD_VERSION = 1;
const SCOPE = self.registration.scope;
const SCOPE_PATH = new URL(SCOPE).pathname;
const ORIGIN = new URL(SCOPE).origin;
const CACHE = 'ue-od-v1:' + SCOPE_PATH;
// the stock worker's caches for this scope: a visitor who ran the stock page here gets the room back
const STOCK_CACHES = ['ue-data-v1', 'ue-data-v2:' + SCOPE_PATH];
const PARAMS = new URL(self.location.href).searchParams;
const ISOLATE = PARAMS.get('isolate') === '1';
const MANIFEST_URL = new URL('ondemand.json', SCOPE).href;
const INTERNAL = new URL('__od/', SCOPE).href;   // this worker's own Cache Storage keys (never fetched)
const FORMAT = 'ue-ondemand/1';

// Tunables
const RUN_BLOCKS = 16;              // most blocks one network request asks for (a longer read is several requests side by side)
const MEM_BLOCKS = 48;              // recently used blocks kept as Blobs in memory (a run of small reads in one block)
const RAM_BYTES = 512 * 1024 * 1024; // the blocks a visit that does not keep its data holds in this worker's memory (least recently used out)
const SLIVER_MAX = 16 * 1024;       // a read this small (and at most 1/16 of a block) of an uncompressed file whose blocks are
                                    // nowhere yet is fetched exactly (the fetch backend sizes every .ucas with bytes=0-0)
const STREAM_MIN = 8 * 1024 * 1024; // a read this large is answered as a stream (the module compiles while it arrives)
const MANIFEST_RETRY_MS = 10000;
// Failures (S0). A transient failure (the connection dropped, or stalled: no byte for a while; HTTP 408, 429 or 5xx) is tried
// again after a pause that doubles from RETRY_BASE_MS up to RETRY_MAX_MS, with +-25 % jitter (or a 429's or 503's Retry-After when
// it asks for longer, up to RETRY_AFTER_MAX_MS), for as long as the read's budget lasts: an engine read must end well inside the
// engine's own 20 s deadline for a container batch (WasmIoWorker.cpp, RangeDeadlineMs), so it gets READ_BUDGET_MS and then fails
// as before (the engine retries a network error itself); a prefetch has no engine deadline and gets PREFETCH_BUDGET_MS, then its
// job fails (the game shows the failure with a Retry). A 404 or another 4xx is final at once; a block whose CRC is wrong is
// fetched CRC_RETRIES more times (a damaged copy on the host does not mend).
// Stalls: a run whose request has had no byte for STALL_RUN_MS while no other request of this worker had one for
// STALL_QUIET_MS (so a request queued behind the browser's other connections is never taken for a stalled one), or no byte for
// STALL_HARD_MS whatever the others do, is stopped and retried as a dropped connection.
// (Web/test_sw_ondemand.mjs shortens these through self.__odTune.)
const TUNE = Object.assign({
  RETRY_BASE_MS: 500, RETRY_MAX_MS: 8000, RETRY_AFTER_MAX_MS: 30000, READ_BUDGET_MS: 14000, PREFETCH_BUDGET_MS: 30000, CRC_RETRIES: 1,
  STALL_RUN_MS: 8000, STALL_QUIET_MS: 4000, STALL_HARD_MS: 30000,
  // (a page's own lock: asked for this often, for this long after the page last said it lives)
  PAGE_LOCK_ASK_MS: 1000, PAGE_LOCK_WATCH_MS: 30000,
}, typeof self.__odTune === 'object' && self.__odTune ? self.__odTune : {});
let lastByteAt = Date.now();          // the last byte any request of this worker received (the stall rule's shared clock)
const STATS_QUIET_MS = 3000;        // a 'SW OD STATS' line this long after the last network activity

// ---------------------------------------------------------------------------------------------------------------------------
// Messages to the pages (index.html shows 'log' lines in its console; wasm-loader.js reads 'progress'). The messages of one turn of
// this thread (a read's runs log a line each) go out together, after one look for the pages instead of one each
let outbox = null;
function post(message) {
  if (outbox) { outbox.push(message); return; }
  outbox = [message];
  queueMicrotask(() => {
    const batch = outbox;
    outbox = null;
    try {
      self.clients.matchAll({ type: 'window' }).then((clients) => { for (const c of clients) for (const m of batch) c.postMessage(m); }, () => {});
    } catch (e) { /* no clients */ }
  });
}
function log(text) { post({ type: 'log', text: 'SW OD ' + text }); }
const shortName = (url) => String(url).split('?')[0].split('/').pop();

// ---------------------------------------------------------------------------------------------------------------------------
// CRC-32 (IEEE, as Python's zlib.crc32), eight bytes a step ("slicing by 8": eight tables of 256, the k-th the CRC of a byte followed
// by k zero bytes). Every block from the network is checked on the worker's one thread, which also answers the engine's reads: a byte
// a step cost a preset switch tens of milliseconds of that thread (the performance audit's profile)
const CRC_TABLES = (() => {
  const t = new Int32Array(256 * 8);
  for (let n = 0; n < 256; n++) { let c = n; for (let k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ (c >>> 1) : c >>> 1; t[n] = c; }
  for (let n = 0; n < 256; n++) for (let k = 1; k < 8; k++) t[k * 256 + n] = t[(k - 1) * 256 + n] >>> 8 ^ t[t[(k - 1) * 256 + n] & 255];
  return t;
})();
function crc32(bytes) {
  const T = CRC_TABLES, n = bytes.length;
  let c = -1, i = 0;
  // (the words read little-endian from the bytes, so no alignment and no DataView is needed)
  for (const end = n - (n & 7); i < end; i += 8) {
    const a = c ^ (bytes[i] | bytes[i + 1] << 8 | bytes[i + 2] << 16 | bytes[i + 3] << 24);
    const b = bytes[i + 4] | bytes[i + 5] << 8 | bytes[i + 6] << 16 | bytes[i + 7] << 24;
    c = T[1792 + (a & 255)] ^ T[1536 + (a >>> 8 & 255)] ^ T[1280 + (a >>> 16 & 255)] ^ T[1024 + (a >>> 24)]
      ^ T[768 + (b & 255)] ^ T[512 + (b >>> 8 & 255)] ^ T[256 + (b >>> 16 & 255)] ^ T[b >>> 24];
  }
  for (; i < n; i++) c = T[(c ^ bytes[i]) & 255] ^ (c >>> 8);
  return (c ^ -1) >>> 0;
}
const hex8 = (n) => n.toString(16).padStart(8, '0');

async function inflateRaw(bytes) {
  const stream = new Blob([bytes]).stream().pipeThrough(new DecompressionStream('deflate-raw'));
  return new Uint8Array(await new Response(stream).arrayBuffer());
}

// The byte planes of a block stored with "sh": N (web_publish.py --codec zstd tries 0 and 4 for every file and keeps the smaller):
// the stored block holds all the first bytes of its N-byte units, then all the second bytes, and so on, then the rest that does not
// fill a unit (floats, whose exponent and high mantissa bytes then compress together). This puts the units back.
function unshuffle(planes, n) {
  const units = Math.floor(planes.length / n), out = new Uint8Array(planes.length);
  for (let k = 0; k < n; k++) for (let i = 0, from = k * units, to = k; i < units; i++, from++, to += n) out[to] = planes[from];
  out.set(planes.subarray(units * n), units * n);
  return out;
}
// One block's own bytes from its stored ones (a stored block as long as the block itself is raw: web_publish.py stores a block
// that does not shrink as it is)
async function decodeBlock(L, stored, own) {
  if (!L.z || stored.length >= own) return stored;
  if (L.z === 'zstd') {
    // (the worker's thread does nothing else meanwhile: stats.decodeMs is what the decoding costs it, decodeLongest its longest stall)
    const t0 = performance.now();
    const out = new Uint8Array(own);
    zstdDecompress(stored, out);
    const planes = L.sh > 1 ? unshuffle(out, L.sh) : out;
    const took = performance.now() - t0;
    stats.decodeMs += took;
    stats.decodeBytes += own;
    if (took > stats.decodeLongest) stats.decodeLongest = took;
    return planes;
  }
  return inflateRaw(stored);
}

// ---------------------------------------------------------------------------------------------------------------------------
// zstd decoder. A block stored with z "zstd" is one independent zstd frame (web_publish.py --codec zstd, Tools/zstd_blocks.mjs).
// This is fzstd 0.1.1, https://github.com/101arrowz/fzstd (npm fzstd-0.1.1.tgz, sha1 a3da29f2fff45070ca90073f866d97e0c56a4a52),
// esm/index.mjs unchanged except that the exports and the streaming Decompress class are left out and the rest sits in a function.
// Its license:
//
//   MIT License
//
//   Copyright (c) 2020 Arjun Barrett
//
//   Permission is hereby granted, free of charge, to any person obtaining a copy
//   of this software and associated documentation files (the "Software"), to deal
//   in the Software without restriction, including without limitation the rights
//   to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
//   copies of the Software, and to permit persons to whom the Software is
//   furnished to do so, subject to the following conditions:
//
//   The above copyright notice and this permission notice shall be included in all
//   copies or substantial portions of the Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
//   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
//   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
//   AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
//   LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
//   OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
//   SOFTWARE.
//
const zstdDecompress = (() => {
  // Some numerical data is initialized as -1 even when it doesn't need initialization to help the JIT infer types
  // aliases for shorter compressed code (most minifers don't do this)
  var ab = ArrayBuffer, u8 = Uint8Array, u16 = Uint16Array, i16 = Int16Array, u32 = Uint32Array, i32 = Int32Array;
  var slc = function (v, s, e) {
      if (u8.prototype.slice)
          return u8.prototype.slice.call(v, s, e);
      if (s == null || s < 0)
          s = 0;
      if (e == null || e > v.length)
          e = v.length;
      var n = new u8(e - s);
      n.set(v.subarray(s, e));
      return n;
  };
  var fill = function (v, n, s, e) {
      if (u8.prototype.fill)
          return u8.prototype.fill.call(v, n, s, e);
      if (s == null || s < 0)
          s = 0;
      if (e == null || e > v.length)
          e = v.length;
      for (; s < e; ++s)
          v[s] = n;
      return v;
  };
  var cpw = function (v, t, s, e) {
      if (u8.prototype.copyWithin)
          return u8.prototype.copyWithin.call(v, t, s, e);
      if (s == null || s < 0)
          s = 0;
      if (e == null || e > v.length)
          e = v.length;
      while (s < e) {
          v[t++] = v[s++];
      }
  };
  /**
   * Codes for errors generated within this library
   */
  var ZstdErrorCode = {
      InvalidData: 0,
      WindowSizeTooLarge: 1,
      InvalidBlockType: 2,
      FSEAccuracyTooHigh: 3,
      DistanceTooFarBack: 4,
      UnexpectedEOF: 5
  };
  // error codes
  var ec = [
      'invalid zstd data',
      'window size too large (>2046MB)',
      'invalid block type',
      'FSE accuracy too high',
      'match distance too far back',
      'unexpected EOF'
  ];
  var err = function (ind, msg, nt) {
      var e = new Error(msg || ec[ind]);
      e.code = ind;
      if (Error.captureStackTrace)
          Error.captureStackTrace(e, err);
      if (!nt)
          throw e;
      return e;
  };
  var rb = function (d, b, n) {
      var i = 0, o = 0;
      for (; i < n; ++i)
          o |= d[b++] << (i << 3);
      return o;
  };
  var b4 = function (d, b) { return (d[b] | (d[b + 1] << 8) | (d[b + 2] << 16) | (d[b + 3] << 24)) >>> 0; };
  // read Zstandard frame header
  var rzfh = function (dat, w) {
      var n3 = dat[0] | (dat[1] << 8) | (dat[2] << 16);
      if (n3 == 0x2FB528 && dat[3] == 253) {
          // Zstandard
          var flg = dat[4];
          //    single segment       checksum             dict flag     frame content flag
          var ss = (flg >> 5) & 1, cc = (flg >> 2) & 1, df = flg & 3, fcf = flg >> 6;
          if (flg & 8)
              err(0);
          // byte
          var bt = 6 - ss;
          // dict bytes
          var db = df == 3 ? 4 : df;
          // dictionary id
          var di = rb(dat, bt, db);
          bt += db;
          // frame size bytes
          var fsb = fcf ? (1 << fcf) : ss;
          // frame source size
          var fss = rb(dat, bt, fsb) + ((fcf == 1) && 256);
          // window size
          var ws = fss;
          if (!ss) {
              // window descriptor
              var wb = 1 << (10 + (dat[5] >> 3));
              ws = wb + (wb >> 3) * (dat[5] & 7);
          }
          if (ws > 2145386496)
              err(1);
          var buf = new u8((w == 1 ? (fss || ws) : w ? 0 : ws) + 12);
          buf[0] = 1, buf[4] = 4, buf[8] = 8;
          return {
              b: bt + fsb,
              y: 0,
              l: 0,
              d: di,
              w: (w && w != 1) ? w : buf.subarray(12),
              e: ws,
              o: new i32(buf.buffer, 0, 3),
              u: fss,
              c: cc,
              m: Math.min(131072, ws)
          };
      }
      else if (((n3 >> 4) | (dat[3] << 20)) == 0x184D2A5) {
          // skippable
          return b4(dat, 4) + 8;
      }
      err(0);
  };
  // most significant bit for nonzero
  var msb = function (val) {
      var bits = 0;
      for (; (1 << bits) <= val; ++bits)
          ;
      return bits - 1;
  };
  // read finite state entropy
  var rfse = function (dat, bt, mal) {
      // table pos
      var tpos = (bt << 3) + 4;
      // accuracy log
      var al = (dat[bt] & 15) + 5;
      if (al > mal)
          err(3);
      // size
      var sz = 1 << al;
      // probabilities symbols  repeat   index   high threshold
      var probs = sz, sym = -1, re = -1, i = -1, ht = sz;
      // optimization: single allocation is much faster
      var buf = new ab(512 + (sz << 2));
      var freq = new i16(buf, 0, 256);
      // same view as freq
      var dstate = new u16(buf, 0, 256);
      var nstate = new u16(buf, 512, sz);
      var bb1 = 512 + (sz << 1);
      var syms = new u8(buf, bb1, sz);
      var nbits = new u8(buf, bb1 + sz);
      while (sym < 255 && probs > 0) {
          var bits = msb(probs + 1);
          var cbt = tpos >> 3;
          // mask
          var msk = (1 << (bits + 1)) - 1;
          var val = ((dat[cbt] | (dat[cbt + 1] << 8) | (dat[cbt + 2] << 16)) >> (tpos & 7)) & msk;
          // mask (1 fewer bit)
          var msk1fb = (1 << bits) - 1;
          // max small value
          var msv = msk - probs - 1;
          // small value
          var sval = val & msk1fb;
          if (sval < msv)
              tpos += bits, val = sval;
          else {
              tpos += bits + 1;
              if (val > msk1fb)
                  val -= msv;
          }
          freq[++sym] = --val;
          if (val == -1) {
              probs += val;
              syms[--ht] = sym;
          }
          else
              probs -= val;
          if (!val) {
              do {
                  // repeat byte
                  var rbt = tpos >> 3;
                  re = ((dat[rbt] | (dat[rbt + 1] << 8)) >> (tpos & 7)) & 3;
                  tpos += 2;
                  sym += re;
              } while (re == 3);
          }
      }
      if (sym > 255 || probs)
          err(0);
      var sympos = 0;
      // sym step (coprime with sz - formula from zstd source)
      var sstep = (sz >> 1) + (sz >> 3) + 3;
      // sym mask
      var smask = sz - 1;
      for (var s = 0; s <= sym; ++s) {
          var sf = freq[s];
          if (sf < 1) {
              dstate[s] = -sf;
              continue;
          }
          // This is split into two loops in zstd to avoid branching, but as JS is higher-level that is unnecessary
          for (i = 0; i < sf; ++i) {
              syms[sympos] = s;
              do {
                  sympos = (sympos + sstep) & smask;
              } while (sympos >= ht);
          }
      }
      // After spreading symbols, should be zero again
      if (sympos)
          err(0);
      for (i = 0; i < sz; ++i) {
          // next state
          var ns = dstate[syms[i]]++;
          // num bits
          var nb = nbits[i] = al - msb(ns);
          nstate[i] = (ns << nb) - sz;
      }
      return [(tpos + 7) >> 3, {
              b: al,
              s: syms,
              n: nbits,
              t: nstate
          }];
  };
  // read huffman
  var rhu = function (dat, bt) {
      //  index  weight count
      var i = 0, wc = -1;
      //    buffer             header byte
      var buf = new u8(292), hb = dat[bt];
      // huffman weights
      var hw = buf.subarray(0, 256);
      // rank count
      var rc = buf.subarray(256, 268);
      // rank index
      var ri = new u16(buf.buffer, 268);
      // NOTE: at this point bt is 1 less than expected
      if (hb < 128) {
          // end byte, fse decode table
          var _a = rfse(dat, bt + 1, 6), ebt = _a[0], fdt = _a[1];
          bt += hb;
          var epos = ebt << 3;
          // last byte
          var lb = dat[bt];
          if (!lb)
              err(0);
          //  state1   state2   state1 bits   state2 bits
          var st1 = 0, st2 = 0, btr1 = fdt.b, btr2 = btr1;
          // fse pos
          // pre-increment to account for original deficit of 1
          var fpos = (++bt << 3) - 8 + msb(lb);
          for (;;) {
              fpos -= btr1;
              if (fpos < epos)
                  break;
              var cbt = fpos >> 3;
              st1 += ((dat[cbt] | (dat[cbt + 1] << 8)) >> (fpos & 7)) & ((1 << btr1) - 1);
              hw[++wc] = fdt.s[st1];
              fpos -= btr2;
              if (fpos < epos)
                  break;
              cbt = fpos >> 3;
              st2 += ((dat[cbt] | (dat[cbt + 1] << 8)) >> (fpos & 7)) & ((1 << btr2) - 1);
              hw[++wc] = fdt.s[st2];
              btr1 = fdt.n[st1];
              st1 = fdt.t[st1];
              btr2 = fdt.n[st2];
              st2 = fdt.t[st2];
          }
          if (++wc > 255)
              err(0);
      }
      else {
          wc = hb - 127;
          for (; i < wc; i += 2) {
              var byte = dat[++bt];
              hw[i] = byte >> 4;
              hw[i + 1] = byte & 15;
          }
          ++bt;
      }
      // weight exponential sum
      var wes = 0;
      for (i = 0; i < wc; ++i) {
          var wt = hw[i];
          // bits must be at most 11, same as weight
          if (wt > 11)
              err(0);
          wes += wt && (1 << (wt - 1));
      }
      // max bits
      var mb = msb(wes) + 1;
      // table size
      var ts = 1 << mb;
      // remaining sum
      var rem = ts - wes;
      // must be power of 2
      if (rem & (rem - 1))
          err(0);
      hw[wc++] = msb(rem) + 1;
      for (i = 0; i < wc; ++i) {
          var wt = hw[i];
          ++rc[hw[i] = wt && (mb + 1 - wt)];
      }
      // huf buf
      var hbuf = new u8(ts << 1);
      //    symbols                      num bits
      var syms = hbuf.subarray(0, ts), nb = hbuf.subarray(ts);
      ri[mb] = 0;
      for (i = mb; i > 0; --i) {
          var pv = ri[i];
          fill(nb, i, pv, ri[i - 1] = pv + rc[i] * (1 << (mb - i)));
      }
      if (ri[0] != ts)
          err(0);
      for (i = 0; i < wc; ++i) {
          var bits = hw[i];
          if (bits) {
              var code = ri[bits];
              fill(syms, i, code, ri[bits] = code + (1 << (mb - bits)));
          }
      }
      return [bt, {
              n: nb,
              b: mb,
              s: syms
          }];
  };
  // Tables generated using this:
  // https://gist.github.com/101arrowz/a979452d4355992cbf8f257cbffc9edd
  // default literal length table
  var dllt = /*#__PURE__*/ rfse(/*#__PURE__*/ new u8([
      81, 16, 99, 140, 49, 198, 24, 99, 12, 33, 196, 24, 99, 102, 102, 134, 70, 146, 4
  ]), 0, 6)[1];
  // default match length table
  var dmlt = /*#__PURE__*/ rfse(/*#__PURE__*/ new u8([
      33, 20, 196, 24, 99, 140, 33, 132, 16, 66, 8, 33, 132, 16, 66, 8, 33, 68, 68, 68, 68, 68, 68, 68, 68, 36, 9
  ]), 0, 6)[1];
  // default offset code table
  var doct = /*#__PURE__ */ rfse(/*#__PURE__*/ new u8([
      32, 132, 16, 66, 102, 70, 68, 68, 68, 68, 36, 73, 2
  ]), 0, 5)[1];
  // bits to baseline
  var b2bl = function (b, s) {
      var len = b.length, bl = new i32(len);
      for (var i = 0; i < len; ++i) {
          bl[i] = s;
          s += 1 << b[i];
      }
      return bl;
  };
  // literal length bits
  var llb = /*#__PURE__ */ new u8(( /*#__PURE__ */new i32([
      0, 0, 0, 0, 16843009, 50528770, 134678020, 202050057, 269422093
  ])).buffer, 0, 36);
  // literal length baseline
  var llbl = /*#__PURE__ */ b2bl(llb, 0);
  // match length bits
  var mlb = /*#__PURE__ */ new u8(( /*#__PURE__ */new i32([
      0, 0, 0, 0, 0, 0, 0, 0, 16843009, 50528770, 117769220, 185207048, 252579084, 16
  ])).buffer, 0, 53);
  // match length baseline
  var mlbl = /*#__PURE__ */ b2bl(mlb, 3);
  // decode huffman stream
  var dhu = function (dat, out, hu) {
      var len = dat.length, ss = out.length, lb = dat[len - 1], msk = (1 << hu.b) - 1, eb = -hu.b;
      if (!lb)
          err(0);
      var st = 0, btr = hu.b, pos = (len << 3) - 8 + msb(lb) - btr, i = -1;
      for (; pos > eb && i < ss;) {
          var cbt = pos >> 3;
          var val = (dat[cbt] | (dat[cbt + 1] << 8) | (dat[cbt + 2] << 16)) >> (pos & 7);
          st = ((st << btr) | val) & msk;
          out[++i] = hu.s[st];
          pos -= (btr = hu.n[st]);
      }
      if (pos != eb || i + 1 != ss)
          err(0);
  };
  // decode huffman stream 4x
  // TODO: use workers to parallelize
  var dhu4 = function (dat, out, hu) {
      var bt = 6;
      var ss = out.length, sz1 = (ss + 3) >> 2, sz2 = sz1 << 1, sz3 = sz1 + sz2;
      dhu(dat.subarray(bt, bt += dat[0] | (dat[1] << 8)), out.subarray(0, sz1), hu);
      dhu(dat.subarray(bt, bt += dat[2] | (dat[3] << 8)), out.subarray(sz1, sz2), hu);
      dhu(dat.subarray(bt, bt += dat[4] | (dat[5] << 8)), out.subarray(sz2, sz3), hu);
      dhu(dat.subarray(bt), out.subarray(sz3), hu);
  };
  // read Zstandard block
  var rzb = function (dat, st, out) {
      var _a;
      var bt = st.b;
      //    byte 0        block type
      var b0 = dat[bt], btype = (b0 >> 1) & 3;
      st.l = b0 & 1;
      var sz = (b0 >> 3) | (dat[bt + 1] << 5) | (dat[bt + 2] << 13);
      // end byte for block
      var ebt = (bt += 3) + sz;
      if (btype == 1) {
          if (bt >= dat.length)
              return;
          st.b = bt + 1;
          if (out) {
              fill(out, dat[bt], st.y, st.y += sz);
              return out;
          }
          return fill(new u8(sz), dat[bt]);
      }
      if (ebt > dat.length)
          return;
      if (btype == 0) {
          st.b = ebt;
          if (out) {
              out.set(dat.subarray(bt, ebt), st.y);
              st.y += sz;
              return out;
          }
          return slc(dat, bt, ebt);
      }
      if (btype == 2) {
          //    byte 3        lit btype     size format
          var b3 = dat[bt], lbt = b3 & 3, sf = (b3 >> 2) & 3;
          // lit src size  lit cmp sz 4 streams
          var lss = b3 >> 4, lcs = 0, s4 = 0;
          if (lbt < 2) {
              if (sf & 1)
                  lss |= (dat[++bt] << 4) | ((sf & 2) && (dat[++bt] << 12));
              else
                  lss = b3 >> 3;
          }
          else {
              s4 = sf;
              if (sf < 2)
                  lss |= ((dat[++bt] & 63) << 4), lcs = (dat[bt] >> 6) | (dat[++bt] << 2);
              else if (sf == 2)
                  lss |= (dat[++bt] << 4) | ((dat[++bt] & 3) << 12), lcs = (dat[bt] >> 2) | (dat[++bt] << 6);
              else
                  lss |= (dat[++bt] << 4) | ((dat[++bt] & 63) << 12), lcs = (dat[bt] >> 6) | (dat[++bt] << 2) | (dat[++bt] << 10);
          }
          ++bt;
          // add literals to end - can never overlap with backreferences because unused literals always appended
          var buf = out ? out.subarray(st.y, st.y + st.m) : new u8(st.m);
          // starting point for literals
          var spl = buf.length - lss;
          if (lbt == 0)
              buf.set(dat.subarray(bt, bt += lss), spl);
          else if (lbt == 1)
              fill(buf, dat[bt++], spl);
          else {
              // huffman table
              var hu = st.h;
              if (lbt == 2) {
                  var hud = rhu(dat, bt);
                  // subtract description length
                  lcs += bt - (bt = hud[0]);
                  st.h = hu = hud[1];
              }
              else if (!hu)
                  err(0);
              (s4 ? dhu4 : dhu)(dat.subarray(bt, bt += lcs), buf.subarray(spl), hu);
          }
          // num sequences
          var ns = dat[bt++];
          if (ns) {
              if (ns == 255)
                  ns = (dat[bt++] | (dat[bt++] << 8)) + 0x7F00;
              else if (ns > 127)
                  ns = ((ns - 128) << 8) | dat[bt++];
              // symbol compression modes
              var scm = dat[bt++];
              if (scm & 3)
                  err(0);
              var dts = [dmlt, doct, dllt];
              for (var i = 2; i > -1; --i) {
                  var md = (scm >> ((i << 1) + 2)) & 3;
                  if (md == 1) {
                      // rle buf
                      var rbuf = new u8([0, 0, dat[bt++]]);
                      dts[i] = {
                          s: rbuf.subarray(2, 3),
                          n: rbuf.subarray(0, 1),
                          t: new u16(rbuf.buffer, 0, 1),
                          b: 0
                      };
                  }
                  else if (md == 2) {
                      // accuracy log 8 for offsets, 9 for others
                      _a = rfse(dat, bt, 9 - (i & 1)), bt = _a[0], dts[i] = _a[1];
                  }
                  else if (md == 3) {
                      if (!st.t)
                          err(0);
                      dts[i] = st.t[i];
                  }
              }
              var _b = st.t = dts, mlt = _b[0], oct = _b[1], llt = _b[2];
              var lb = dat[ebt - 1];
              if (!lb)
                  err(0);
              var spos = (ebt << 3) - 8 + msb(lb) - llt.b, cbt = spos >> 3, oubt = 0;
              var lst = ((dat[cbt] | (dat[cbt + 1] << 8)) >> (spos & 7)) & ((1 << llt.b) - 1);
              cbt = (spos -= oct.b) >> 3;
              var ost = ((dat[cbt] | (dat[cbt + 1] << 8)) >> (spos & 7)) & ((1 << oct.b) - 1);
              cbt = (spos -= mlt.b) >> 3;
              var mst = ((dat[cbt] | (dat[cbt + 1] << 8)) >> (spos & 7)) & ((1 << mlt.b) - 1);
              for (++ns; --ns;) {
                  var llc = llt.s[lst];
                  var lbtr = llt.n[lst];
                  var mlc = mlt.s[mst];
                  var mbtr = mlt.n[mst];
                  var ofc = oct.s[ost];
                  var obtr = oct.n[ost];
                  cbt = (spos -= ofc) >> 3;
                  var ofp = 1 << ofc;
                  var off = ofp + (((dat[cbt] | (dat[cbt + 1] << 8) | (dat[cbt + 2] << 16) | (dat[cbt + 3] << 24)) >>> (spos & 7)) & (ofp - 1));
                  cbt = (spos -= mlb[mlc]) >> 3;
                  var ml = mlbl[mlc] + (((dat[cbt] | (dat[cbt + 1] << 8) | (dat[cbt + 2] << 16)) >> (spos & 7)) & ((1 << mlb[mlc]) - 1));
                  cbt = (spos -= llb[llc]) >> 3;
                  var ll = llbl[llc] + (((dat[cbt] | (dat[cbt + 1] << 8) | (dat[cbt + 2] << 16)) >> (spos & 7)) & ((1 << llb[llc]) - 1));
                  cbt = (spos -= lbtr) >> 3;
                  lst = llt.t[lst] + (((dat[cbt] | (dat[cbt + 1] << 8)) >> (spos & 7)) & ((1 << lbtr) - 1));
                  cbt = (spos -= mbtr) >> 3;
                  mst = mlt.t[mst] + (((dat[cbt] | (dat[cbt + 1] << 8)) >> (spos & 7)) & ((1 << mbtr) - 1));
                  cbt = (spos -= obtr) >> 3;
                  ost = oct.t[ost] + (((dat[cbt] | (dat[cbt + 1] << 8)) >> (spos & 7)) & ((1 << obtr) - 1));
                  if (off > 3) {
                      st.o[2] = st.o[1];
                      st.o[1] = st.o[0];
                      st.o[0] = off -= 3;
                  }
                  else {
                      var idx = off - (ll != 0);
                      if (idx) {
                          off = idx == 3 ? st.o[0] - 1 : st.o[idx];
                          if (idx > 1)
                              st.o[2] = st.o[1];
                          st.o[1] = st.o[0];
                          st.o[0] = off;
                      }
                      else
                          off = st.o[0];
                  }
                  for (var i = 0; i < ll; ++i) {
                      buf[oubt + i] = buf[spl + i];
                  }
                  oubt += ll, spl += ll;
                  var stin = oubt - off;
                  if (stin < 0) {
                      var len = -stin;
                      var bs = st.e + stin;
                      if (len > ml)
                          len = ml;
                      for (var i = 0; i < len; ++i) {
                          buf[oubt + i] = st.w[bs + i];
                      }
                      oubt += len, ml -= len, stin = 0;
                  }
                  for (var i = 0; i < ml; ++i) {
                      buf[oubt + i] = buf[stin + i];
                  }
                  oubt += ml;
              }
              if (oubt != spl) {
                  while (spl < buf.length) {
                      buf[oubt++] = buf[spl++];
                  }
              }
              else
                  oubt = buf.length;
              if (out)
                  st.y += oubt;
              else
                  buf = slc(buf, 0, oubt);
          }
          else if (out) {
              st.y += lss;
              if (spl) {
                  for (var i = 0; i < lss; ++i) {
                      buf[i] = buf[spl + i];
                  }
              }
          }
          else if (spl)
              buf = slc(buf, spl);
          st.b = ebt;
          return buf;
      }
      err(2);
  };
  // concat
  var cct = function (bufs, ol) {
      if (bufs.length == 1)
          return bufs[0];
      var buf = new u8(ol);
      for (var i = 0, b = 0; i < bufs.length; ++i) {
          var chk = bufs[i];
          buf.set(chk, b);
          b += chk.length;
      }
      return buf;
  };
  /**
   * Decompresses Zstandard data
   * @param dat The input data
   * @param buf The output buffer. If unspecified, the function will allocate
   *            exactly enough memory to fit the decompressed data. If your
   *            data has multiple frames and you know the output size, specifying
   *            it will yield better performance.
   * @returns The decompressed data
   */
  function decompress(dat, buf) {
      var bufs = [], nb = +!buf;
      var bt = 0, ol = 0;
      for (; dat.length;) {
          var st = rzfh(dat, nb || buf);
          if (typeof st == 'object') {
              if (nb) {
                  buf = null;
                  if (st.w.length == st.u) {
                      bufs.push(buf = st.w);
                      ol += st.u;
                  }
              }
              else {
                  bufs.push(buf);
                  st.e = 0;
              }
              for (; !st.l;) {
                  var blk = rzb(dat, st, buf);
                  if (!blk)
                      err(5);
                  if (buf)
                      st.e = st.y;
                  else {
                      bufs.push(blk);
                      ol += blk.length;
                      cpw(st.w, 0, blk.length);
                      st.w.set(blk, st.w.length - blk.length);
                  }
              }
              bt = st.b + (st.c * 4);
          }
          else
              bt = st;
          dat = dat.subarray(bt);
      }
      return cct(bufs, ol);
  }
  return decompress;
})();

// ---------------------------------------------------------------------------------------------------------------------------
// The layout (ondemand.json). A file entry:
//   {size, sha1, bs, crc, segs, [z, c, sh]}
//   bs: block size (bytes of the file per block; the last block is shorter); crc: 8 hex digits per block, the CRC-32 of the
//   block's own bytes; z: "deflate-raw" or "zstd" when blocks are stored compressed (one raw deflate stream or one zstd frame
//   each), with c: each block's stored size (a block whose stored size equals its own size is stored raw); sh: the byte planes a
//   zstd block was split into before compression (see unshuffle; absent: none); segs: [[data index, offset, length], ...], the
//   file's stored bytes in order, as spans of the data files (data: [{url, size, sha1}], url relative to base; base relative to
//   this scope or absolute)
// A file's layout as this worker uses it: {path, url, type (its answers' Content-Type), size, sha1, bs, n, z, sh, starts (stored offset of
// each block, n + 1), crc, segs, ra}
function layoutOf(path, f, data) {
  const why = (text) => { throw new Error(path + ': ' + text); };
  const whole = (x) => Number.isSafeInteger(x) && x >= 0;
  if (!f || !whole(f.size) || !/^[0-9a-f]{40}$/i.test(f.sha1 || '')) why('size or sha1');
  const bs = f.bs;
  if (!whole(bs) || bs <= 0) why('block size');
  const n = Math.ceil(f.size / bs);
  if (typeof f.crc !== 'string' || f.crc.length !== n * 8) why('crc');
  const z = f.z || null;
  if (z && z !== 'deflate-raw' && z !== 'zstd') why('compression ' + z);
  // sh: the byte planes the blocks were split into before compression (zstd only; see unshuffle)
  const sh = f.sh === undefined ? 0 : f.sh;
  if (sh !== 0 && (z !== 'zstd' || !Number.isInteger(sh) || sh < 2 || sh > 16)) why('byte planes ' + sh);
  const starts = new Float64Array(n + 1);
  for (let i = 0; i < n; i++) {
    const own = Math.min(bs, f.size - i * bs);
    const stored = z ? f.c && f.c[i] : own;
    if (!whole(stored) || stored > own || (stored === 0 && own > 0)) why('stored size of block ' + i);
    starts[i + 1] = starts[i] + stored;
  }
  const segs = [];
  let at = 0;
  for (const s of f.segs || []) {
    const [index, off, len] = s;
    const d = data[index];
    if (!d || !whole(off) || !whole(len) || len === 0 || off + len > d.size) why('segment ' + JSON.stringify(s));
    segs.push({ data: d, off, len, at });
    at += len;
  }
  if (at !== starts[n]) why(`segments cover ${at} bytes, the blocks ${starts[n]}`);
  const ra = whole(f.ra) ? f.ra : 0;   // most blocks read ahead of a reader that goes through the file in order (0: none)
  return { path, url: new URL(path, SCOPE).href, type: typeOf(path), size: f.size, sha1: f.sha1.toLowerCase(), bs, n, z, sh, starts,
    crc: f.crc.toLowerCase(), segs, ra };
}
// The stored bytes [s, e) of a file as requests: one piece per data file they lie in, in order
function mapSpan(L, s, e) {
  const out = [];
  for (const seg of L.segs) {
    const a = Math.max(s, seg.at), b = Math.min(e, seg.at + seg.len);
    if (a < b) out.push({ data: seg.data, from: seg.off + (a - seg.at), to: seg.off + (b - seg.at) });
  }
  return out;
}
const blockSize = (L, i) => Math.min(L.bs, L.size - i * L.bs);

const layouts = new Map();   // file sha1 -> layout, from every list this worker read (a tab on the previous build still reads)
function indexManifest(json) {
  if (!json || json.format !== FORMAT || !Array.isArray(json.data) || typeof json.files !== 'object') return null;
  const base = new URL(json.base || '', SCOPE).href;
  const data = json.data.map((d) => ({ url: new URL(d.url, base).href, size: d.size, sha1: d.sha1 || '' }));
  const files = new Map();
  for (const [path, f] of Object.entries(json.files)) {
    try {
      const L = layoutOf(path, f, data);
      files.set(L.url, L);
      layouts.set(L.sha1 + ':' + L.size, L);
    } catch (e) {
      log('LIST_ENTRY_BAD ' + e.message + ': read from the network as it is');
    }
  }
  const startup = json.startup && typeof json.startup === 'object' ? json.startup : null;
  // named byte spans of listed files ("groups": {name: [[path, offset, length], ...]}; web_publish.py build --groups), which the
  // game prefetches by name ('mwh-prefetch')
  const groups = new Map();
  if (json.groups && typeof json.groups === 'object') {
    for (const [name, spans] of Object.entries(json.groups)) {
      if (!Array.isArray(spans)) continue;
      const out = [];
      for (const s of spans) {
        if (!Array.isArray(s) || s.length !== 3) continue;
        const L = files.get(new URL(s[0], SCOPE).href);
        if (L && Number.isSafeInteger(s[1]) && Number.isSafeInteger(s[2]) && s[1] >= 0 && s[2] > 0 && s[1] + s[2] <= L.size) out.push({ L, from: s[1], len: s[2] });
      }
      if (out.length) groups.set(name, out);
    }
  }
  // the share of the start-up set's bytes a start had read when the engine was ready (web_publish.py startup): what the cover needs
  const startupReady = Number.isFinite(json.startup_ready) && json.startup_ready > 0.05 && json.startup_ready <= 1 ? json.startup_ready : 0.7;
  return { id: json.id || '', base, data, files, startup, startupReady, groups };
}

// ---------------------------------------------------------------------------------------------------------------------------
// Storage. Nothing is written to the browser before the visitor chose to keep the data (Web/mwh-storage.js asks on the cover, before this
// worker is registered). The choice is the data cache's existence: the page creates the cache when the visitor ticks "Keep downloaded
// data on this browser" and deletes it with "Delete downloaded data"; this worker looks (caches.has) when it starts, at each page's
// 'bind' and when the page says ('mwh-keep'). Without the cache, a visit is memory only: every block lives in a byte-capped LRU of plain
// buffers in this worker (RAM_BYTES; no Cache Storage, OPFS or IndexedDB write is made by it, and a block that was let go is fetched
// again), the list is not kept, and every request goes to the network with cache 'no-store', so the browser's HTTP cache keeps nothing.
let keeping = false;
let keepReady = null;
function setKeeping(on) {
  if (on === keeping) return;
  keeping = stats.keeping = on;
  cacheHandle = null;
  if (!on) { for (const waiting of storeQueue.splice(0)) waiting.d.resolve(); storeWaiting.clear(); }
  log(on ? 'STORAGE keeping: the visitor chose to keep the data in this browser' : 'STORAGE memory only: nothing is written to this browser');
}
function checkKeep() {
  return keepReady = caches.has(CACHE).then((has) => setKeeping(has), () => setKeeping(false));
}
// The Cache API's few calls this worker makes (match, put, keys, delete), over memory
class RamCache {
  constructor(limit) { this.limit = limit; this.blocks = new Map(); this.lists = new Map(); this.bytes = 0; }
  async match(key) {
    const bytes = this.lists.get(key) || this.blocks.get(key);
    if (!bytes) return undefined;
    if (this.blocks.has(key)) { this.blocks.delete(key); this.blocks.set(key, bytes); }
    return { blob: async () => new Blob([bytes]), json: async () => JSON.parse(new TextDecoder().decode(bytes)) };
  }
  async put(key, response) { this.putBytes(key, new Uint8Array(await response.arrayBuffer())); }
  putBytes(key, bytes) {
    if (key.startsWith(INTERNAL + 'list/')) { this.lists.set(key, bytes); return; }
    const old = this.blocks.get(key);
    if (old) { this.bytes -= old.length; this.blocks.delete(key); }
    this.blocks.set(key, bytes);
    this.bytes += bytes.length;
    while (this.bytes > this.limit && this.blocks.size > 1) {
      const [k, v] = this.blocks.entries().next().value;
      this.blocks.delete(k);
      this.bytes -= v.length;
    }
    stats.ramBlocks = this.blocks.size;
    stats.ramBytes = this.bytes;
  }
  async keys() { return [...this.lists.keys(), ...this.blocks.keys()].map((url) => ({ url })); }
  async delete(request) {
    const key = typeof request === 'string' ? request : request.url;
    const old = this.blocks.get(key);
    if (old) { this.bytes -= old.length; this.blocks.delete(key); }
    return this.lists.delete(key) || !!old;
  }
}
const ram = new RamCache(TUNE.RAM_BYTES || RAM_BYTES);
keepReady = checkKeep();

// The list: fetched at each navigation (no-cache; no-store without the visitor's choice), the last good one kept in Cache Storage (offline, a host error)
let manifestPromise = null;
let killed = false;
let cacheHandle = null;
const openCache = async () => {
  await keepReady;
  if (!keeping) return ram;
  return cacheHandle || (cacheHandle = caches.open(CACHE).catch((e) => { cacheHandle = null; throw e; }));
};
// (null when the store does not open: the blocks then come from the network)
const cacheOrNull = () => openCache().catch(() => null);
function manifest() {
  if (!manifestPromise) {
    manifestPromise = (async () => {
      let json = null;
      try {
        await keepReady;
        const r = await fetch(MANIFEST_URL, { cache: keeping ? 'no-cache' : 'no-store' });
        if (!r.ok) throw new Error('HTTP ' + r.status);
        json = await r.json();
        if (json && json.sw === 'off') { await killSwitch(); return null; }
        await keepManifest(json);
      } catch (e) {
        setTimeout(() => { manifestPromise = null; }, MANIFEST_RETRY_MS);
        json = await storedManifest('current');
        log(`LIST_FAILED ${e}: ${json ? 'using the last good list' : 'no list kept, every request goes to the network'}`);
      }
      // the previous build's layouts too, for a tab still on it
      if (!layouts.size) { const prev = await storedManifest('previous'); if (prev) indexManifest(prev); }
      return json ? indexManifest(json) : null;
    })();
  }
  return manifestPromise;
}
async function storedManifest(which) {
  try { const r = await (await openCache()).match(INTERNAL + 'list/' + which); return r ? await r.json() : null; } catch (e) { return null; }
}
async function keepManifest(json) {
  try {
    const cache = await openCache();
    const old = await storedManifest('current');
    if (old && old.id !== json.id) await cache.put(INTERNAL + 'list/previous', new Response(JSON.stringify(old)));
    if (!old || old.id !== json.id) await cache.put(INTERNAL + 'list/current', new Response(JSON.stringify(json)));
  } catch (e) { /* quota: the list is fetched again next time */ }
}
async function killSwitch() {
  if (killed) return;
  killed = true;
  log('OFF: the host turned the data cache off (ondemand.json {"sw":"off"})');
  post({ type: 'sw-off' });
  cacheHandle = null;
  await caches.delete(CACHE);
  await self.registration.unregister();
}

// Each page reads the build it booted with: the page posts the wasm-cache.json it read ('bind'), and a read whose file the
// page's list names with another sha1 than the current list uses that build's layout (kept from the previous list)
const bound = new Map();   // window client id -> {map: url -> 'sha1:size', at}
function bind(id, files) {
  const map = new Map();
  for (const f of files) if (f && f.url && f.sha1) map.set(new URL(f.url, SCOPE).href, String(f.sha1).toLowerCase() + ':' + f.size);
  bound.set(id, { map, at: Date.now() });
  if (bound.size > 16) bound.delete(bound.keys().next().value);
}
function bindingFor(clientId) {
  if (clientId && bound.has(clientId)) return bound.get(clientId);
  // an engine Worker (the IO worker, a pthread) is not bound: the newest page's list
  let newest = null;
  for (const b of bound.values()) if (!newest || b.at > newest.at) newest = b;
  return newest;
}
async function layoutFor(url, clientId) {
  const m = await manifest();
  if (!m) return null;
  const current = m.files.get(url) || null;
  const b = bindingFor(clientId);
  const want = b && b.map.get(url);
  if (want && current && want !== current.sha1 + ':' + current.size) {
    const old = layouts.get(want);
    if (old) return old;
    log(`STALE ${shortName(url)}: this page's build lists ${want}, no layout for it is known; reading the current build's`);
  }
  return current;
}

// ---------------------------------------------------------------------------------------------------------------------------
// Statistics (the /__sw report and the 'SW OD STATS' line)
const stats = { version: OD_VERSION, reads: 0, whole: 0, heads: 0, served: 0, netRequests: 0, netBytes: 0, netBlocks: 0,
  slivers: 0, cacheBlocks: 0, memBlocks: 0, joined: 0, retries: 0, failures: 0, aheadBlocks: 0, aheadUsed: 0, ignored: {},
  decodeMs: 0, decodeBytes: 0, decodeLongest: 0, files: {}, storeBroken: false,
  // storage: the mode, what the worker wrote to the browser (Cache Storage puts and the milliseconds they took on this thread), what it
  // holds in memory, and the CRC-32 checks (the milliseconds they took on this thread)
  keeping: false, cachePuts: 0, cachePutMs: 0, ramBlocks: 0, ramBytes: 0, crcBlocks: 0, crcMs: 0, crcBytes: 0 };
const fileStats = (L) => stats.files[L.path] || (stats.files[L.path] = { read: 0, net: 0, requests: 0, blocks: 0 });
// (each chunk from the network only notes its time; the one timer looks again when it is due)
let statsTimer = 0;
let netAt = 0;
function netActivity() {
  netAt = Date.now();
  if (!statsTimer) statsTimer = setTimeout(statsLine, STATS_QUIET_MS);
}
function statsLine() {
  const quiet = Date.now() - netAt;
  if (quiet < STATS_QUIET_MS) { statsTimer = setTimeout(statsLine, STATS_QUIET_MS - quiet); return; }
  statsTimer = 0;
  log(`STATS reads ${stats.reads} (${stats.whole} whole), served ${stats.served} bytes; network ${stats.netRequests} requests, ` +
    `${stats.netBytes} bytes, ${stats.netBlocks} blocks, ${stats.slivers} slivers; read ahead ${stats.aheadBlocks} blocks ` +
    `(${stats.startupBlocks || 0} listed as start-up blocks), ` +
    `${stats.aheadUsed} of them read since; from cache ${stats.cacheBlocks} blocks, memory ${stats.memBlocks}; ` +
    `decoded ${stats.decodeBytes} bytes in ${Math.round(stats.decodeMs)} ms (the longest block ${Math.round(stats.decodeLongest)} ms); ignored ${JSON.stringify(stats.ignored)}`);
}

// ---------------------------------------------------------------------------------------------------------------------------
// Blocks: memory (a few recent Blobs), then Cache Storage, then the network. One promise per block in flight, so reads that
// meet in a block share its one download
const memory = new Map();   // key -> Blob (insertion order: oldest first)
const inflight = new Map(); // key -> Promise<Blob>
let storeBroken = false;
const blockKey = (L, i) => `${INTERNAL}b/${L.sha1}/${L.size}/${L.bs}/${i}`;
const sliverKey = (L, first, last) => `${INTERNAL}s/${L.sha1}/${L.size}/${first}-${last}`;
// p is key's download until it settles
function track(key, p) {
  const drop = () => inflight.delete(key);
  inflight.set(key, p);
  p.then(drop, drop);
  return p;
}
// a block on its way: whoever fetches it resolves it (or rejects it)
function expect(key) {
  const d = deferred();
  track(key, d.promise);
  return d;
}
function memGet(key) {
  const blob = memory.get(key);
  if (blob) { memory.delete(key); memory.set(key, blob); }
  // (a block memory let go of while its cache write still waits its turn: the queued one)
  return blob || storeWaiting.get(key);
}
function memPut(key, blob) {
  memory.delete(key);
  memory.set(key, blob);
  while (memory.size > MEM_BLOCKS) memory.delete(memory.keys().next().value);
}
// The cache writes wait their turn, one at a time, each after the thread has had a turn for other work: a preset's or a hair's
// switch fetches hundreds of blocks, and their writes all started at once kept this thread (which answers the engine's next reads)
// busy through the switch. A block is in memory (memPut) and handed on before its write, so nothing waits for it but the event
// that keeps the worker alive until it is written (ctx.holds)
const storeQueue = [];
const storeWaiting = new Map();
let storeRunning = false;
function store(key, blob, bytes) {
  if (storeBroken) return Promise.resolve();
  if (!keeping) {
    // memory only: no Cache Storage write, no queue, no copy of the block (its bytes are put in the LRU as they are)
    if (bytes) ram.putBytes(key, bytes);
    else return blob.arrayBuffer().then((b) => { ram.putBytes(key, new Uint8Array(b)); }, () => {});
    return Promise.resolve();
  }
  const d = deferred();
  storeQueue.push({ key, blob, d });
  storeWaiting.set(key, blob);
  if (!storeRunning) drainStores();
  return d.promise;
}
async function drainStores() {
  storeRunning = true;
  try {
    while (storeQueue.length) {
      await sleep(0);
      const { key, blob, d } = storeQueue.shift();
      if (!storeBroken && keeping) {
        const t0 = performance.now();
        try {
          await (await openCache()).put(key, new Response(blob, { headers: { 'Content-Type': 'application/octet-stream' } }));
          stats.cachePuts++;
          stats.cachePutMs += performance.now() - t0;
        } catch (e) {
          if (!storeBroken) {
            storeBroken = stats.storeBroken = true;
            log(`STORE_BROKEN ${e}: blocks are read from the network from now on`);
            post({ type: 'storage-low' });
          }
        }
      }
      if (storeWaiting.get(key) === blob) storeWaiting.delete(key);
      d.resolve();
    }
  } finally {
    storeRunning = false;
  }
}
function deferred() {
  let resolve, reject;
  const promise = new Promise((a, b) => { resolve = a; reject = b; });
  promise.catch(() => {});
  return { promise, resolve, reject };
}
// blocks nobody waits for any more (their prefetch let them go)
function letGo(items) {
  for (const it of items) it.d.reject(new DOMException('let go', 'AbortError'));
}
// Read-ahead: a reader that goes through a file in order (the fetch backend reads a loose file 1 MiB at a time, each read
// waiting for the one before) gets the next blocks asked for with its read, so it waits for one request per window instead of
// one per block. The window doubles with each read in order (2, 4, 8, ... up to the file's "ra" blocks) and is topped up when
// half of it is left; a read out of order resets it. Only files whose list entry has "ra" (web_publish.py: loose files, not
// IoStore containers or paks, whose readers jump about and batch their own reads), and never past the file's end
const sequence = new Map();    // file sha1:size -> {next, count, ahead}
const aheadKeys = new Set();   // keys of blocks fetched ahead and not read yet
function readAhead(L, b0, b1) {
  if (!L.ra) return b1;
  const id = L.sha1 + ':' + L.size;
  const s = sequence.get(id) || { next: -1, count: 0, ahead: -1 };
  s.count = b0 === s.next || b0 === s.next - 1 ? s.count + 1 : 0;
  s.next = b1 + 1;
  if (s.count === 0) s.ahead = b1;
  sequence.set(id, s);
  if (sequence.size > 64) sequence.delete(sequence.keys().next().value);
  const window = s.count ? Math.min(L.ra, 2 << Math.min(s.count - 1, 10)) : 0;
  if (!window || s.ahead - b1 >= window / 2) return b1;
  const to = Math.min(L.n - 1, b1 + window);
  s.ahead = Math.max(s.ahead, to);
  return to;
}
// The start-up record: every block read from a page load on, per file and in the order of first read, logged as one
// 'SW OD STARTUP {json}' line at the page's ready release ('prefetch-late') and again, with everything read until then, when the
// game says its first view is complete ('mwh-startup-mark'), which ends the record (as do STARTUP_RECORD_MS). web_publish.py
// build --startup <console.log> (or its 'startup' command on a published folder) turns the fullest line into the list's
// "startup" set: [[path, first block, last block], ...] in the order a start read them. This worker loads that set as soon as the
// page's module is in (its whole read ended, or 'prefetch-tier', the stock page's post after its compile, whichever comes first),
// in that order, STARTUP_RUN_BLOCKS blocks a request, through the prefetch queue at the lowest priority: the link carries the
// start's data while the engine starts, and a game prefetch (a pick) still goes first. The blocks a start reads, measured, and
// no other.
const STARTUP_RECORD_MS = 180000;
const STARTUP_RUN_BLOCKS = 4;
const STARTUP_PRIORITY = 1000;
let recording = true;
let recordingSince = Date.now();
let startupPending = true;       // (both start again with each page load: the fetch handler's navigation)
const startupRead = new Map();   // path -> {sha1, blocks: Set}
const startupOrder = [];         // [path, first, last] in the order of first read
function noteRead(L, first, last) {
  if (!recording) return;
  if (Date.now() - recordingSince > STARTUP_RECORD_MS) { recording = false; return; }
  let r = startupRead.get(L.path);
  if (!r) startupRead.set(L.path, r = { sha1: L.sha1, blocks: new Set() });
  for (let i = first; i <= last; i++) {
    if (r.blocks.has(i)) continue;
    r.blocks.add(i);
    const prev = startupOrder[startupOrder.length - 1];
    if (prev && prev[0] === L.path && prev[2] === i - 1) prev[2] = i; else startupOrder.push([L.path, i, i]);
  }
}
function startupRecord() {
  const out = { __order: startupOrder.map((s) => s.slice()) };
  for (const [path, r] of startupRead) {
    const sorted = [...r.blocks].sort((a, b) => a - b);
    const spans = [];
    for (const i of sorted) { const s = spans[spans.length - 1]; if (s && i === s[1] + 1) s[1] = i; else spans.push([i, i]); }
    out[path] = { sha1: r.sha1, blocks: spans };
  }
  return out;
}
// The list's start-up set as [[L, first, last], ...] in its order
function startupSpans(m) {
  const out = [];
  for (const s of Array.isArray(m.startup) ? m.startup : []) {
    if (!Array.isArray(s) || s.length !== 3) continue;
    const [path, a, b] = s;
    const L = m.files.get(new URL(path, SCOPE).href);
    if (L && Number.isSafeInteger(a) && Number.isSafeInteger(b) && a >= 0 && b < L.n && a <= b) out.push([L, a, b]);
  }
  return out;
}
async function loadStartup(why) {
  if (!startupPending) return;
  startupPending = false;
  const m = await manifest();
  if (!m || !m.startup) return;
  const spans = startupSpans(m);
  const job = newJob('startup', null, STARTUP_PRIORITY, 'start-up set');
  const cache = await cacheOrNull();
  // which blocks are here already (looked up first: the queue only gets whole runs, so a pump meanwhile never starts half a run)
  const wanted = [];
  for (const [L, a, b] of spans) {
    for (let i = a; i <= b; i++) {
      const key = blockKey(L, i);
      let here = memory.has(key) || inflight.has(key);
      if (!here) { try { here = !!(cache && await cache.match(key)); } catch (e) { here = false; } }
      wanted.push({ L, i, key, here });
    }
  }
  // (runs of consecutive missing blocks of one file in the list's order: a block that is here ends a run)
  const runs = [];
  let run = null;
  for (const w of wanted) {
    const size = blockSize(w.L, w.i);
    job.total += size;
    if (w.here || memory.has(w.key) || inflight.has(w.key)) { job.loaded += size; run = null; continue; }
    const it = { L: w.L, i: w.i, key: w.key, d: jobBlock(job, w.key, size), ahead: false };
    const prev = run && run[run.length - 1];
    if (prev && prev.L === w.L && w.i === prev.i + 1 && run.length < STARTUP_RUN_BLOCKS) run.push(it);
    else runs.push(run = [it]);
  }
  for (const r of runs) queuePush({ job, L: r[0].L, run: r });
  job.runsLeft = runs.length;
  const blocks = wanted.length;
  stats.startupBlocks = blocks;
  log(`STARTUP ${blocks} blocks of the list's start-up set (${job.total - job.loaded} bytes to fetch in ${job.runsLeft} run(s)) load now: ${why}`);
  // the cover's bar follows these (Web/mwh-cover.js): the bytes in, of the whole set, and the share the engine needs before it is ready
  const report = (done) => post({ type: 'mwh-startup-progress', loaded: job.loaded, total: job.total, ready: m.startupReady, done });
  if (job.runsLeft === 0) { job.ended = true; report(true); return; }
  prefetchJobs.set(job.id, job);
  pumpPrefetch();
  report(false);
  const ticker = setInterval(() => report(false), 500);
  try { await job.promise; } finally { clearInterval(ticker); report(true); }
}
// Promises of blocks first..last of L (each a Blob of the block's own bytes). ctx.holds collects the work a fetch event waits for;
// blocks past readTo (read-ahead) are asked for in the same runs but not counted as read
function requestBlocks(L, first, last, ctx, readTo = last) {
  const out = [];
  const lookup = [];
  if (readTo >= first && !ctx.whole) noteRead(L, first, readTo);
  for (let i = first; i <= last; i++) {
    const key = blockKey(L, i);
    if (i <= readTo && aheadKeys.delete(key)) stats.aheadUsed++;
    else if (i > readTo && (memory.has(key) || inflight.has(key))) continue;   // (ahead and already here or coming)
    const held = memGet(key);
    if (held) { stats.memBlocks++; out.push(Promise.resolve(held)); continue; }
    let p = inflight.get(key);
    if (p) {
      stats.joined++;
      if (i <= readTo) promoteQueued(key, ENGINE_READ);   // (a block a prefetch has queued: its run starts now)
    } else {
      const d = expect(key);
      p = d.promise;
      lookup.push({ i, key, d, ahead: i > readTo });
    }
    out.push(p);
  }
  if (lookup.length) ctx.holds.push(lookupThenFetch(L, lookup, ctx));
  return out;   // (one promise per block first..readTo, in order; read-ahead blocks after them)
}
async function lookupThenFetch(L, items, ctx) {
  const cache = await cacheOrNull();
  const missing = [];
  await Promise.all(items.map(async (it) => {
    let hit = null;
    try { hit = cache ? await cache.match(it.key) : null; } catch (e) { hit = null; }
    if (hit) {
      const blob = await hit.blob();
      if (blob.size === blockSize(L, it.i)) { stats.cacheBlocks++; memPut(it.key, blob); it.d.resolve(blob); return; }
    }
    missing.push(it);
  }));
  if (!missing.length) return;
  for (const it of missing) if (it.ahead) { aheadKeys.add(it.key); stats.aheadBlocks++; }
  missing.sort((a, b) => a.i - b.i);
  const runs = [];
  for (const it of missing) {
    const run = runs[runs.length - 1];
    if (run && it.i === run[run.length - 1].i + 1 && run.length < RUN_BLOCKS) run.push(it);
    else runs.push([it]);
  }
  await Promise.all(runs.map((run) => fetchRun(L, run, ctx)));
}

class HttpError extends Error {
  constructor(status, text, extra) { super(text); this.status = status; Object.assign(this, extra || {}); }
}
// The retry rule (TUNE, above): the pause before the next try of a failed request, or -1 when it is final. t: {n, crc, started}
function retryWait(err, stalled, t, budget) {
  const crcBad = err instanceof HttpError && err.crc === true;
  const status = err instanceof HttpError ? err.status : 0;
  if (!(stalled || crcBad || !(err instanceof HttpError) || status >= 500 || status === 429 || status === 408)) return -1;
  let wait = Math.min(TUNE.RETRY_MAX_MS, TUNE.RETRY_BASE_MS * 2 ** t.n) * (0.75 + 0.5 * Math.random());
  if (err instanceof HttpError && err.retryAfterMs > wait) wait = Math.min(err.retryAfterMs, TUNE.RETRY_AFTER_MAX_MS);
  if (crcBad) return t.crc < TUNE.CRC_RETRIES ? wait : -1;
  return Date.now() - t.started + wait <= budget ? wait : -1;
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
// Retry-After: seconds, or an HTTP date (ms from now; 0 when absent or unreadable)
function retryAfterMs(response) {
  const v = response.headers.get('Retry-After');
  if (!v) return 0;
  if (/^\s*\d+\s*$/.test(v)) return Number(v) * 1000;
  const at = Date.parse(v);
  return Number.isFinite(at) ? Math.max(0, at - Date.now()) : 0;
}
// Development test hook, only in a worker published with `web_publish.py build --dev-hooks` (which sets DEV_HOOKS; a published
// build for visitors has it off and never reads the parameter): a page opened with ?mwhdev_block=<text> makes this worker's
// network requests for data files whose URL contains <text> fail as a dropped connection fails (the fetch rejects; with
// &mwhdev_block_status=<code>, the host answers that HTTP status instead; with &mwhdev_block_after=<seconds>, only from that long
// after the worker first saw the parameter, so the containers mount at start and a later download fails; with
// &mwhdev_block_until=<seconds>, no longer from then on: a host that comes back), so a game's handling of a real failed download
// can be tested in the real fetch path. Read from the open pages' addresses (a first visit's page is not controlled yet), at most
// every 2 s; without the parameter nothing is blocked.
const DEV_HOOKS = false;
let testBlock = null, testBlockStatus = 0, testBlockAfter = 0, testBlockUntil = 0, testBlockSeen = 0, testBlockRead = 0;
async function testBlocked(url) {
  if (!DEV_HOOKS) return;
  if (Date.now() - testBlockRead > 2000) {
    testBlockRead = Date.now();
    let pages = [];
    try { pages = await self.clients.matchAll({ type: 'window', includeUncontrolled: true }); } catch (e) { pages = []; }
    testBlock = null; testBlockStatus = 0; testBlockAfter = 0; testBlockUntil = 0;
    for (const page of pages) {
      try {
        const q = new URL(page.url).searchParams;
        if (q.get('mwhdev_block')) {
          testBlock = q.get('mwhdev_block');
          testBlockStatus = parseInt(q.get('mwhdev_block_status') || '0', 10) || 0;
          testBlockAfter = parseFloat(q.get('mwhdev_block_after') || '0') || 0;
          testBlockUntil = parseFloat(q.get('mwhdev_block_until') || '0') || 0;
          if (!testBlockSeen) testBlockSeen = Date.now();
        }
      } catch (e) { /* not a URL */ }
    }
  }
  const since = Date.now() - testBlockSeen;
  if (!testBlock || !url.includes(testBlock) || since < testBlockAfter * 1000 || (testBlockUntil > 0 && since >= testBlockUntil * 1000)) return;
  log(`TEST_BLOCK ${shortName(url)} (mwhdev_block=${testBlock}${testBlockStatus ? ', status ' + testBlockStatus : ''})`);
  if (testBlockStatus) throw new HttpError(testBlockStatus, `HTTP ${testBlockStatus} for ${shortName(url)} (mwhdev_block)`);
  throw new TypeError('Failed to fetch (mwhdev_block)');
}
// One request: bytes [from, to) of a data file, as a body reader. A request for a whole data file has no Range header (a host
// may then compress it on the wire); any other is a Range request answered 206 (a host that answers 200 has its prefix skipped).
// priority: the browser's own order for requests waiting for a connection ('high' for the engine's reads, 'low' for prefetches)
async function openPiece(piece, signal, priority) {
  const whole = piece.from === 0 && piece.to === piece.data.size;
  const url = piece.data.url + (piece.data.sha1 ? '?v=' + piece.data.sha1.slice(0, 16) : '');
  const init = { cache: 'no-store', credentials: 'omit', mode: 'cors' };
  if (signal) init.signal = signal;
  if (priority) init.priority = priority;
  if (!whole) init.headers = { Range: `bytes=${piece.from}-${piece.to - 1}` };
  stats.netRequests++;
  await testBlocked(url);
  const response = await fetch(url, init);
  let skip = 0;
  if (whole ? response.status !== 200 : response.status !== 206) {
    if (!whole && response.status === 200) {
      skip = piece.from;
      log(`NO_RANGES ${shortName(url)}: the host answered a range with the whole file`);
    } else {
      if (response.body) response.body.cancel().catch(() => {});
      throw new HttpError(response.status, `HTTP ${response.status} for ${shortName(url)} ${init.headers ? init.headers.Range : '(whole)'}`,
        { retryAfterMs: response.status === 429 || response.status === 503 ? retryAfterMs(response) : 0 });
    }
  }
  const answered = response.headers.get('Content-Range');
  if (!whole && skip === 0 && answered !== null && !answered.trim().startsWith(`bytes ${piece.from}-${piece.to - 1}/`)) {
    if (response.body) response.body.cancel().catch(() => {});
    throw new HttpError(502, `${shortName(url)}: asked bytes ${piece.from}-${piece.to - 1}, the host answered ${answered}`);
  }
  if (!response.body) throw new HttpError(502, `${shortName(url)}: no body`);
  return { reader: response.body.getReader(), skip, want: piece.to - piece.from, url };
}
// The stall rule (above) over one try of a read from the network (a run of blocks, or a sliver): w.stalled once it trips, and the
// try's requests stopped (w.ac; signal, a let-go prefetch's, stops them too). stop() ends the watch (more than once is fine)
function stallWatch(signal) {
  const w = { ac: new AbortController(), stalled: false, byteAt: Date.now() };
  const timer = setInterval(() => {
    const now = Date.now(), quiet = now - w.byteAt;
    if ((quiet >= TUNE.STALL_RUN_MS && now - lastByteAt >= TUNE.STALL_QUIET_MS) || quiet >= TUNE.STALL_HARD_MS) { w.stalled = true; w.ac.abort(); }
  }, Math.max(20, Math.min(1000, TUNE.STALL_RUN_MS / 4)));
  const abort = () => w.ac.abort();
  if (signal) { if (signal.aborted) w.ac.abort(); else signal.addEventListener('abort', abort); }
  w.stop = () => { clearInterval(timer); if (signal) signal.removeEventListener('abort', abort); };
  return w;
}
// One try's pieces fetched in order (requests of priority under w), each chunk of their bytes handed to take (awaited when it
// returns a promise)
async function readPieces(L, pieces, w, priority, take) {
  const fs = fileStats(L);
  for (const piece of pieces) {
    w.byteAt = Date.now();
    const open = await openPiece(piece, w.ac.signal, priority);
    w.byteAt = lastByteAt = Date.now();
    fs.requests++;
    let skip = open.skip, got = 0;
    for (;;) {
      const { done, value } = await open.reader.read();
      if (done) break;
      w.byteAt = lastByteAt = Date.now();
      stats.netBytes += value.length;
      fs.net += value.length;
      netActivity();
      let chunk = value;
      if (skip) { const n = Math.min(skip, chunk.length); skip -= n; chunk = chunk.subarray(n); if (!chunk.length) continue; }
      if (got + chunk.length > open.want) chunk = chunk.subarray(0, open.want - got);
      got += chunk.length;
      if (chunk.length) { const p = take(chunk); if (p) await p; }
      if (got >= open.want) { open.reader.cancel().catch(() => {}); break; }
    }
    if (got !== open.want) throw new HttpError(502, `${shortName(open.url)}: ${got} of ${open.want} bytes`);
  }
}
// A run of consecutive missing blocks: their stored bytes as one span, fetched as one request per data file it touches, and each
// block handed on as soon as its own bytes are in (decoded, checked, stored). tries: this run's earlier attempts (the retry rule)
async function fetchRun(L, run, ctx, tries) {
  const t = tries || { n: 0, crc: 0, started: Date.now() };
  const attempt = t.n;
  const a = run[0].i, b = run[run.length - 1].i;
  const s = L.starts[a], e = L.starts[b + 1];
  const pieces = mapSpan(L, s, e);
  const fs = fileStats(L);
  let next = 0;                 // the next block of the run to hand on
  const pending = [];           // arrived stored bytes not yet handed on (chunks)
  let pendingBytes = 0;
  let at = s;                   // stored offset of pending's first byte
  const take = (count) => {
    const out = new Uint8Array(count);
    let filled = 0;
    while (filled < count) {
      const chunk = pending[0];
      const n = Math.min(chunk.length, count - filled);
      out.set(chunk.subarray(0, n), filled);
      filled += n;
      if (n === chunk.length) pending.shift(); else pending[0] = chunk.subarray(n);
    }
    pendingBytes -= count;
    at += count;
    return out;
  };
  const handOn = async () => {
    while (next < run.length && at + pendingBytes >= L.starts[run[next].i + 1]) {
      const it = run[next];
      const stored = take(L.starts[it.i + 1] - L.starts[it.i]);
      const own = blockSize(L, it.i);
      // (a block that does not decode is a bad block like one whose CRC is wrong: fetched once more, then a 502)
      const bytes = await decodeBlock(L, stored, own).catch((e) => { throw new HttpError(502, `${L.path} block ${it.i}: it does not decode (${e && e.message || e})`, { crc: true }); });
      if (bytes.length !== own) throw new HttpError(502, `${L.path} block ${it.i}: ${bytes.length} bytes, the list says ${own}`);
      const crcAt = performance.now();
      const crc = hex8(crc32(bytes));
      stats.crcBlocks++; stats.crcBytes += bytes.length; stats.crcMs += performance.now() - crcAt;
      if (crc !== L.crc.substr(it.i * 8, 8)) throw new HttpError(502, `${L.path} block ${it.i}: CRC ${crc}, the list says ${L.crc.substr(it.i * 8, 8)}`, { crc: true });
      const blob = new Blob([bytes]);
      memPut(it.key, blob);
      stats.netBlocks++;
      fs.blocks++;
      ctx.holds.push(store(it.key, blob, bytes));
      it.d.resolve(blob);
      next++;
    }
  };
  log(`NET ${L.path} blocks ${a}-${b} (${e - s} stored bytes${attempt ? ', again (' + attempt + ')' : ''}${ctx.prefetch ? ', prefetch ' + ctx.prefetch : ''}) <- ` +
    pieces.map((p) => `${shortName(p.data.url)} ${p.from}-${p.to - 1}`).join(' + '));
  // the run's own stop: the item let go (a prefetch job's signal), or a stall (the rule above: the run is retried)
  const w = stallWatch(ctx.signal);
  try {
    await readPieces(L, pieces, w, ctx.prefetch ? 'low' : 'high', (chunk) => { pending.push(chunk); pendingBytes += chunk.length; return handOn(); });
    await handOn();
    if (next < run.length) throw new HttpError(502, `${L.path}: the run ended at block ${run[next].i}`);
  } catch (err) {
    w.stop();
    const rest = run.slice(next);
    if (ctx.signal && ctx.signal.aborted) {
      // let go: no retry and no failure (nothing waits for these blocks but the prefetch that dropped them)
      log(`LET_GO ${L.path} blocks ${rest.length ? rest[0].i : b}-${b} (prefetch ${ctx.prefetch})`);
      letGo(rest);
      return;
    }
    const why = w.stalled ? 'stalled: no byte for a while' : err.message || String(err);
    const crcBad = err instanceof HttpError && err.crc === true;
    const wait = rest.length ? retryWait(err, w.stalled, t, ctx.prefetch ? TUNE.PREFETCH_BUDGET_MS : TUNE.READ_BUDGET_MS) : -1;
    if (wait >= 0) {
      stats.retries++;
      log(`RETRY ${L.path} blocks ${rest[0].i}-${b} in ${(wait / 1000).toFixed(1)} s (attempt ${t.n + 2}): ${why}`);
      await sleep(wait);
      if (ctx.signal && ctx.signal.aborted) { letGo(rest); return; }
      return fetchRun(L, rest, ctx, { n: t.n + 1, crc: t.crc + (crcBad ? 1 : 0), started: t.started });
    }
    stats.failures++;
    log(`FAILED ${L.path} blocks ${rest.length ? rest[0].i : b}-${b} after ${t.n + 1} attempt(s) in ${((Date.now() - t.started) / 1000).toFixed(1)} s: ${why}`);
    // the pages are told which file (the game counts a failure against the fetches that read that file, MwhWebPrefetch.cpp)
    post({ type: 'mwh-data-failed', path: L.path });
    for (const it of rest) it.d.reject(w.stalled ? new TypeError('Failed to fetch (stalled)') : err);
  } finally {
    w.stop();
  }
}

// ---------------------------------------------------------------------------------------------------------------------------
// Prefetch ('mwh-prefetch' from a page): every block of a set of byte spans (the list's named groups, by name, by folder prefix or
// by path components; or whole files by path prefix), fetched ahead of the engine's own reads, so that a package load and the
// bulk reads that hold an engine thread are then answered from this browser. Many runs side by side, the most urgent job's first
// (the engine reads an item piece after piece and uses about half of a 50 Mbit/s link); the page hears its progress, its end and
// a failure of its own downloads, and a let-go job's downloads stop ('mwh-prefetch-cancel').
// Runs (each up to RUN_BLOCKS blocks: one request per data file it touches) in flight over every job. Fewer than the browser's
// connections to one host over HTTP/1.1 (six): the rest stay free for the engine's own reads. With six, the prefetch runs took
// every connection, and each engine read (a package's header, its imports in other containers, a texture mip) waited for a run
// of up to 16 MiB to end: at 50 Mbit/s the brows', lashes', peach fuzz's and body kit's package loads all ended only when the
// hair's download did, 9-14 s after their own prefetches (S0, Docs/S0_RELEASE.md); at 25 Mbit/s such a wait nears the engine's
// 20 s deadline for a container batch. Over HTTP/2 every request shares one connection and four still fill it.
const PREFETCH_RUNS = 4;
const PROGRESS_MS = 250;      // most one progress message per job this often
const HEARTBEAT_MS = 3000;    // and at least this often (a queued job too: the page then knows the worker is alive)
const prefetchJobs = new Map();   // id -> job
const prefetchQueue = [];         // {job, L, run, prio?}, started by pumpPrefetch (prio: raised above the job's own, see below)
const queuedRuns = new Map();     // block key -> its queued (not started) prefetchQueue entry
let prefetchActive = 0;
// A queued run moves up when something more urgent needs one of its blocks: a job of a better priority that finds them queued by
// another (the body's own fetch for a preset finds its blocks queued by the body's fetch ahead, at the lowest priority, behind
// every game prefetch), or an engine read (a read waits for nothing queued: its run starts now, beside the others)
const ENGINE_READ = -1;
function queuePush(entry) {
  prefetchQueue.push(entry);
  for (const it of entry.run) queuedRuns.set(it.key, entry);
}
function promoteQueued(key, prio) {
  const q = queuedRuns.get(key);
  if (!q || (q.prio ?? q.job.prio) <= prio) return;
  q.prio = prio;
  if (prio === ENGINE_READ) {
    const k = prefetchQueue.indexOf(q);
    if (k >= 0) startQueued(prefetchQueue.splice(k, 1)[0]);
  }
}

// A group's name (a package's, Tools/item_ranges.py) against an item of a prefetch's spec: "<folder>" (that group, or every group
// in that folder and below), "=<folder>" (the groups in that folder only), or [component, ...] (names with those path components,
// in that order: an outfit size's folders wherever its cloth lives)
function groupMatches(name, item) {
  if (typeof item === 'string') {
    if (item.startsWith('=')) {
      const folder = item.slice(1).replace(/\/+$/, '') + '/';
      return name.startsWith(folder) && !name.slice(folder.length).includes('/');
    }
    const prefix = item.endsWith('/') ? item : item + '/';
    return name === item || name.startsWith(prefix);
  }
  if (Array.isArray(item) && item.length) {                                       // these path components, in this order
    let k = 0;
    for (const part of name.split('/')) if (k < item.length && part === item[k]) k++;
    return k === item.length;
  }
  return false;
}
// spec {groups: [item, ...], except: [text, ...], only: [text, ...], files: [path prefix, ...]} -> Map layout -> Set of block
// indices (a group whose name has an "except" text is left out; with "only", a group must have one of its texts)
function prefetchBlocks(m, spec) {
  const want = new Map();
  const add = (L, first, last) => {
    let set = want.get(L);
    if (!set) want.set(L, set = new Set());
    for (let i = first; i <= last; i++) set.add(i);
  };
  const except = (Array.isArray(spec.except) ? spec.except : []).filter((t) => typeof t === 'string' && t);
  const only = (Array.isArray(spec.only) ? spec.only : []).filter((t) => typeof t === 'string' && t);
  for (const item of Array.isArray(spec.groups) ? spec.groups : []) {
    for (const [name, spans] of m.groups) {
      if (!groupMatches(name, item) || except.some((t) => name.includes(t)) || (only.length && !only.some((t) => name.includes(t)))) continue;
      for (const s of spans) add(s.L, Math.floor(s.from / s.L.bs), Math.floor((s.from + s.len - 1) / s.L.bs));
    }
  }
  for (const prefix of Array.isArray(spec.files) ? spec.files : []) {
    if (typeof prefix !== 'string' || !prefix) continue;
    for (const L of m.files.values()) if (L.path.startsWith(prefix) && L.n > 0) add(L, 0, L.n - 1);
  }
  return want;
}
// A job: a page's prefetch (client: the page that asked), or the start-up set (no client: it reports to every page itself)
function newJob(id, client, prio, label) {
  const end = deferred();
  return { id, client, prio, label, ac: new AbortController(), total: 0, loaded: 0, fetched: 0, paths: [], runsLeft: 0, waits: 0,
    ended: false, lastPost: 0, started: Date.now(), heartbeat: 0, promise: end.promise, resolve: end.resolve };
}
// a block the job fetches itself (its bytes count as loaded and fetched once in)
function jobBlock(job, key, size) {
  const d = expect(key);
  d.promise.then(() => { job.loaded += size; job.fetched += size; prefetchProgress(job); }, () => {});
  return d;
}
function prefetchPost(job, state, extra) {
  if (!job.client) return;
  job.lastPost = Date.now();
  try {
    job.client.postMessage({ type: 'mwh-prefetch', id: job.id, state, loaded: job.loaded, total: job.total, paths: job.paths, ...(extra || {}) });
  } catch (e) { /* the page went away */ }
}
function prefetchProgress(job) {
  if (!job.ended && Date.now() - job.lastPost >= PROGRESS_MS) prefetchPost(job, 'progress');
}
function prefetchEnd(job, state, extra) {
  if (job.ended) return;
  job.ended = true;
  clearInterval(job.heartbeat);
  prefetchJobs.delete(job.id);
  const s = (Date.now() - job.started) / 1000;
  log(`PREFETCH ${state} ${job.id} ${job.label}: ${job.loaded} of ${job.total} bytes, ${job.fetched} fetched, ${s.toFixed(1)} s` +
    (extra && extra.path ? ` (${extra.path})` : ''));
  prefetchPost(job, state, extra);
  job.resolve();
}
function startQueued(entry) {
  const { job, L, run } = entry;
  for (const it of run) if (queuedRuns.get(it.key) === entry) queuedRuns.delete(it.key);
  // (a run an engine read waits for is the read's own from now on: fetched as one, even if its job is let go)
  const engine = entry.prio === ENGINE_READ;
  if ((job.ac.signal.aborted || job.ended) && !engine) { letGo(run); return; }
  prefetchActive++;
  const ctx = engine ? { holds: [] } : { holds: [], prefetch: job.id, signal: job.ac.signal };
  fetchRun(L, run, ctx)
    .then(() => Promise.allSettled(run.map((it) => it.d.promise)))
    .then((settled) => Promise.allSettled(ctx.holds).then(() => settled))   // (stored before the job ends: the engine reads them next)
    .then((settled) => {
      prefetchActive--;
      if (!job.ended && !job.ac.signal.aborted && settled.some((r) => r.status === 'rejected')) {
        job.ac.abort();
        prefetchEnd(job, 'failed', { path: L.path });
      } else if (!job.ended && --job.runsLeft === 0 && job.waits === 0) {
        prefetchEnd(job, 'done');
      }
      pumpPrefetch();
    });
}
function pumpPrefetch() {
  const prio = (q) => q.prio ?? q.job.prio;
  while (prefetchActive < PREFETCH_RUNS && prefetchQueue.length) {
    let best = 0;
    for (let k = 1; k < prefetchQueue.length; k++) if (prio(prefetchQueue[k]) < prio(prefetchQueue[best])) best = k;
    startQueued(prefetchQueue.splice(best, 1)[0]);
  }
}
async function startPrefetch(id, spec, prio, client, label) {
  const job = newJob(id, client, Number.isFinite(prio) ? prio : 0, label || '');
  prefetchJobs.set(id, job);
  job.heartbeat = setInterval(() => { if (!job.ended) prefetchPost(job, 'progress'); }, HEARTBEAT_MS);
  try {
    const m = await manifest();
    const want = m ? prefetchBlocks(m, spec || {}) : new Map();
    if (!want.size) { prefetchEnd(job, 'none'); return job.promise; }
    job.paths = [...want.keys()].map((L) => L.path);
    const cache = await cacheOrNull();
    for (const [L, set] of want) {
      const blocks = [...set].sort((a, b) => a - b);
      for (const i of blocks) job.total += blockSize(L, i);
      // here already (memory, the store), on its way (another read: waited for), or fetched by this job
      const found = await Promise.all(blocks.map(async (i) => {
        const key = blockKey(L, i);
        if (memory.has(key)) return 'here';
        if (inflight.has(key)) return 'coming';
        try { const hit = cache ? await cache.match(key) : null; return hit ? 'here' : 'missing'; } catch (e) { return 'missing'; }
      }));
      let run = null;
      for (let k = 0; k < blocks.length; k++) {
        const i = blocks[k], size = blockSize(L, i), key = blockKey(L, i);
        if (found[k] === 'here') { job.loaded += size; continue; }
        const p = inflight.get(key);
        if (found[k] === 'coming' && p) {
          waitForBlock(job, L, i, key, size);
          continue;
        }
        if (p || memory.has(key)) { job.loaded += size; continue; }   // (arrived meanwhile)
        const it = { i, key, d: jobBlock(job, key, size), ahead: false };
        if (run && i === run[run.length - 1].i + 1 && run.length < RUN_BLOCKS) run.push(it);
        else { run = [it]; queuePush({ job, L, run }); job.runsLeft++; }
      }
    }
    log(`PREFETCH start ${id} ${job.label} (priority ${job.prio}): ${job.total} bytes in ${job.paths.length} file(s), ` +
      `${job.total - job.loaded} to fetch in ${job.runsLeft} run(s)`);
    prefetchPost(job, 'progress');
    if (job.runsLeft === 0 && job.waits === 0) prefetchEnd(job, 'done');
    else pumpPrefetch();
  } catch (e) {
    prefetchEnd(job, 'failed', { path: String(e && e.message || e) });
  }
  return job.promise;
}
// A block another read or job has on its way: this job waits for it (at its own priority, if it is still queued). If that one
// fails or is let go, this job fetches the block itself (its own run, its own failure): a job is done only with every byte in
function waitForBlock(job, L, i, key, size) {
  promoteQueued(key, job.prio);   // (queued by a job of a lower priority: it comes at this job's)
  job.waits++;
  inflight.get(key).then(() => { job.loaded += size; prefetchProgress(job); }, () => {
    if (job.ended || job.ac.signal.aborted) return;
    if (memory.has(key)) { job.loaded += size; return; }
    if (inflight.has(key)) { waitForBlock(job, L, i, key, size); return; }
    job.runsLeft++;
    queuePush({ job, L, run: [{ i, key, d: jobBlock(job, key, size), ahead: false }] });
    pumpPrefetch();
  }).finally(() => {
    if (--job.waits === 0 && job.runsLeft === 0 && !job.ended && !job.ac.signal.aborted) prefetchEnd(job, 'done');
  });
}
function cancelPrefetch(id) {
  const job = prefetchJobs.get(id);
  if (!job) return;
  job.ac.abort();
  prefetchEnd(job, 'cancelled');
}

// A small read of an uncompressed file whose blocks are neither in memory, in flight nor stored: its own bytes only
// (exact bytes carry no CRC of their own: only reads this small, which are size probes and headers, take this path)
async function sliver(L, first, last, ctx) {
  if (L.z || last - first + 1 > Math.min(SLIVER_MAX, L.bs / 16)) return null;
  const b0 = Math.floor(first / L.bs), b1 = Math.floor(last / L.bs);
  const cache = await cacheOrNull();
  let blocksStored = true;
  for (let i = b0; i <= b1; i++) {
    const key = blockKey(L, i);
    if (memory.has(key) || inflight.has(key)) return null;
    if (blocksStored && !(cache && await cache.match(key).catch(() => null))) blocksStored = false;
  }
  if (blocksStored) return null;   // the block path reads them from the cache
  const key = sliverKey(L, first, last);
  let p = inflight.get(key);
  if (!p) {
    const once = async () => {
      const chunks = [];
      // (the stall rule of the block runs: a request with no byte is stopped and retried)
      const w = stallWatch(null);
      try {
        await readPieces(L, mapSpan(L, first, last + 1), w, 'high', (chunk) => { chunks.push(chunk); });
      } catch (err) {
        throw w.stalled ? Object.assign(new TypeError('Failed to fetch (stalled)'), { stalled: true }) : err;
      } finally {
        w.stop();
      }
      return chunks;
    };
    p = (async () => {
      const hit = cache ? await cache.match(key).catch(() => null) : null;
      if (hit) { stats.cacheBlocks++; return hit.blob(); }
      const t = { n: 0, crc: 0, started: Date.now() };
      let chunks;
      for (;;) {
        try { chunks = await once(); break; } catch (err) {
          const wait = retryWait(err, err && err.stalled === true, t, TUNE.READ_BUDGET_MS);
          if (wait < 0) {
            stats.failures++;
            log(`FAILED ${L.path} bytes ${first}-${last} after ${t.n + 1} attempt(s): ${err.message || err}`);
            post({ type: 'mwh-data-failed', path: L.path });
            throw err;
          }
          stats.retries++;
          log(`RETRY ${L.path} bytes ${first}-${last} in ${(wait / 1000).toFixed(1)} s (attempt ${t.n + 2}): ${err.message || err}`);
          await sleep(wait);
          t.n++;
        }
      }
      stats.slivers++;
      log(`NET ${L.path} bytes ${first}-${last} (a small read: those bytes only)`);
      const blob = new Blob(chunks);
      ctx.holds.push(store(key, blob));
      return blob;
    })();
    track(key, p);
  } else stats.joined++;
  return p;
}

// ---------------------------------------------------------------------------------------------------------------------------
// Answers
function typeOf(path) {
  if (/\.wasm$/i.test(path)) return 'application/wasm';
  if (/\.m?js$/i.test(path)) return 'text/javascript';
  if (/\.json$/i.test(path)) return 'application/json';
  return 'application/octet-stream';
}
function headers(L, extra) {
  const h = new Headers(extra);
  h.set('Content-Type', L.type);
  h.set('Accept-Ranges', 'bytes');
  h.set('Cache-Control', 'no-store');
  h.set('Cross-Origin-Embedder-Policy', 'require-corp');
  h.set('Cross-Origin-Resource-Policy', 'cross-origin');
  if (ISOLATE) h.set('Cross-Origin-Opener-Policy', 'same-origin');
  h.set('X-UE-Cache', 'od');
  return h;
}
// first..last (inclusive) of L as a body: a Blob of block slices, or a stream for a large span (and the page's whole module read)
function body(L, first, last, ctx, progress) {
  const b0 = Math.floor(first / L.bs), b1 = Math.floor(last / L.bs);
  const cut = (blob, i) => {
    const start = i * L.bs;
    return blob.slice(Math.max(first, start) - start, Math.min(last + 1, start + blob.size) - start);
  };
  const aheadTo = progress ? b1 : readAhead(L, b0, b1);
  if (last - first + 1 < STREAM_MIN && !progress) {
    const own = requestBlocks(L, b0, aheadTo, ctx, b1).slice(0, b1 - b0 + 1);
    return Promise.all(own).then((blobs) => new Blob(blobs.map((blob, k) => cut(blob, b0 + k))));
  }
  if (aheadTo > b1) requestBlocks(L, b1 + 1, aheadTo, ctx, b1);
  // a stream: blocks asked for up to RUN_BLOCKS * 4 ahead of the reader, RUN_BLOCKS * 2 at a time (whole runs, never one
  // block per request), so a large read neither waits block by block nor holds the whole file in memory
  const ahead = RUN_BLOCKS * 4;
  const asked = [];
  let askedTo = b0 - 1;
  const ask = () => {
    if (askedTo >= b1 || askedTo - i >= ahead / 2) return;
    const to = Math.min(b1, Math.max(askedTo, i - 1) + ahead / 2);
    asked.push(...requestBlocks(L, askedTo + 1, to, ctx));
    askedTo = to;
  };
  let i = b0, sent = 0;
  return Promise.resolve(new ReadableStream({
    async pull(controller) {
      if (i > b1) { controller.close(); return; }
      ask();
      ask();
      try {
        const blob = await asked[i - b0];
        asked[i - b0] = null;
        const bytes = new Uint8Array(await cut(blob, i).arrayBuffer());
        sent += bytes.length;
        if (progress) progress(sent);
        controller.enqueue(bytes);
        i++;
      } catch (e) {
        if (ctx.onError) ctx.onError(e);
        controller.error(e);
      }
    },
  }));
}
function fileProblem(L, status) {
  post({ type: 'file-problem', url: L.url, path: L.path, status, expected: L.size, got: -1 });
}
async function answer(L, request, ctx) {
  stats.reads++;
  const fs = fileStats(L);
  if (request.method === 'HEAD') {
    stats.heads++;
    return new Response(null, { status: 200, headers: headers(L, { 'Content-Length': String(L.size) }) });
  }
  const range = request.headers.get('Range');
  let first = 0, last = L.size - 1, partial = false;
  if (range) {
    const m = /^bytes=(\d*)-(\d*)$/.exec(range.trim());
    if (m && (m[1] !== '' || m[2] !== '')) {
      partial = true;
      if (m[1] === '') { first = Math.max(0, L.size - Number(m[2])); }   // the last n bytes
      else { first = Number(m[1]); if (m[2] !== '') last = Math.min(Number(m[2]), L.size - 1); }
      if (first >= L.size || first > last) {
        return new Response(null, { status: 416, headers: headers(L, { 'Content-Range': `bytes */${L.size}`, 'Content-Length': '0' }) });
      }
    }
  }
  const length = last - first + 1;
  fs.read += Math.max(0, length);
  stats.served += Math.max(0, length);
  const h = partial ? headers(L, { 'Content-Range': `bytes ${first}-${last}/${L.size}`, 'Content-Length': String(length) })
    : headers(L, { 'Content-Length': String(L.size) });
  const status = partial ? 206 : 200;
  if (L.size === 0) return new Response(null, { status: 200, headers: h });
  ctx.onError = (err) => fileProblem(L, err instanceof HttpError ? err.status : 0);
  try {
    if (partial) {
      const small = await sliver(L, first, last, ctx);
      if (small) return new Response(small, { status, headers: h });
    } else { stats.whole++; ctx.whole = true; }   // (the page's own whole reads are no start-up record: it makes them itself)
    // the page's own whole reads (its module and script) count for its download bar
    const progress = partial ? null : (sent) => {
      if (sent === L.size || sent % (8 << 20) < L.bs) post({ type: 'progress', url: L.url, loaded: sent, cached: false });
      // (the module is in: the start-up set goes on the link now, while the module compiles)
      // (held by this read's event, so the browser keeps the worker running while the set loads)
      if (sent === L.size && L.type === 'application/wasm' && startupPending) ctx.holds.push(loadStartup('the module is in').catch(() => {}));
    };
    return new Response(await body(L, first, last, ctx, progress), { status, headers: h });
  } catch (err) {
    const code = err instanceof HttpError ? err.status : 0;
    fileProblem(L, code);
    if (!code) throw err;   // the network failed: the reader sees a network error (the engine retries those)
    return new Response(null, { status: code >= 400 && code < 600 ? code : 502, headers: { 'X-UE-Cache': 'od' } });
  }
}

// ---------------------------------------------------------------------------------------------------------------------------
// Isolation fallback (sw.js?isolate=1, meta ue-sw-isolation): COOP and COEP on the game page's navigation and its same-origin
// Worker scripts, so a host that cannot send headers (GitHub Pages) still gets a cross-origin isolated page after one reload
function isGamePage(url) {
  const path = new URL(url).pathname;
  return path === SCOPE_PATH || path === SCOPE_PATH + 'index.html';
}
// what the isolation fallback adds to the game page and its workers (the page contract's COOP, COEP and CORP)
const ISOLATION_HEADERS = [['Cross-Origin-Opener-Policy', 'same-origin'], ['Cross-Origin-Embedder-Policy', 'require-corp'],
  ['Cross-Origin-Resource-Policy', 'cross-origin']];
function isolated(response, request) {
  if (!ISOLATE || !response || response.type === 'opaque' || response.type === 'cors' || response.status === 0) return response;
  const ours = new URL(request.url).origin === ORIGIN;
  const isPage = request.mode === 'navigate';
  const needsHeaders = isPage ? isGamePage(request.url) : ['worker', 'sharedworker'].includes(request.destination);
  if (!ours || !needsHeaders) return response;
  const headers = new Headers(response.headers);
  for (const [name, value] of ISOLATION_HEADERS) headers.set(name, value);
  return new Response(response.body, { status: response.status, statusText: response.statusText, headers });
}

// A new deploy's list: blocks of files that neither it, the previous list nor a bound page names are deleted
async function prune(m) {
  if (!m) return;
  const keep = new Set([...layouts.values()].map((L) => L.sha1 + '/' + L.size));
  for (const b of bound.values()) for (const v of b.map.values()) keep.add(v.replace(':', '/'));
  try {
    const cache = await openCache();
    let dropped = 0;
    for (const request of await cache.keys()) {
      const url = request.url;
      if (!url.startsWith(INTERNAL + 'b/') && !url.startsWith(INTERNAL + 's/')) continue;
      const [sha1, size] = url.slice(INTERNAL.length + 2).split('/');
      if (!keep.has(sha1 + '/' + size)) { await cache.delete(request); dropped++; }
    }
    if (dropped) log(`PRUNED ${dropped} blocks of files no list names`);
  } catch (e) { /* the next navigation prunes */ }
}

// ---------------------------------------------------------------------------------------------------------------------------
self.addEventListener('install', () => self.skipWaiting());
self.addEventListener('activate', (event) => event.waitUntil((async () => {
  for (const name of STOCK_CACHES) { try { await caches.delete(name); } catch (e) { /* none */ } }
  await self.clients.claim();
})()));

// clients.claim() takes every uncontrolled page in scope: not while a ?sw=0 page is open (it bypasses the worker on purpose)
async function claimUnlessBypassed(source) {
  let pages = [];
  try { pages = await self.clients.matchAll({ type: 'window', includeUncontrolled: true }); } catch (e) { pages = []; }
  const bypassed = (page) => { try { return page.url.startsWith(SCOPE) && new URL(page.url).searchParams.get('sw') === '0'; } catch (e) { return false; } };
  if (pages.some(bypassed)) { if (source) source.postMessage({ type: 'log', text: 'SW OD CLAIM skipped: a ?sw=0 page is open' }); return; }
  await self.clients.claim();
}

// A page that was left must not stay in memory (Docs/CYCLE5.md, Performance 2). Chrome keeps the page a tab leaves in its back/forward cache,
// frozen, with its whole renderer (the Wasm memory: 5 GB at a 4K canvas, once more for each visit made in the tab), and evicts a cached page
// that holds a Web Lock somebody else asks for. So the page holds a lock of its own for its whole life and tells this worker its name, now and
// every 20 s (Web/mwh-gpu.js); this worker, which outlives the page, asks for that lock once a second for 30 s after each telling (TUNE). A living
// page just keeps its lock (the request waits and is withdrawn); a page in the cache is evicted by the request; a closed page has released the
// lock, which ends the watch. (A message from the page as it is hidden cannot start this: on a navigation to another site the page is frozen
// before its `pagehide` runs, and the message never leaves.)
const pageLocks = new Map();   // lock name -> the time its watch ends
async function watchPageLock(locks, name) {
  while (Date.now() < pageLocks.get(name)) {
    const abort = new AbortController();
    const timer = setTimeout(() => abort.abort(), TUNE.PAGE_LOCK_ASK_MS);
    try {
      await locks.request(name, { signal: abort.signal }, () => {});
      clearTimeout(timer);
      break;   // granted: the page is gone
    } catch (e) { /* still held: the page lives */ }
  }
  pageLocks.delete(name);
}

self.addEventListener('message', (event) => {
  const data = event.data || {};
  const from = event.source && event.source.id;
  switch (data.type) {
    case 'mwh-page-lock':
      if (typeof data.name === 'string' && /^mwh-page-[a-z0-9]+$/.test(data.name) && self.navigator && self.navigator.locks) {
        const watching = pageLocks.has(data.name);
        pageLocks.set(data.name, Date.now() + TUNE.PAGE_LOCK_WATCH_MS);
        event.waitUntil(watching ? sleep(TUNE.PAGE_LOCK_WATCH_MS) : watchPageLock(self.navigator.locks, data.name));
      }
      break;
    case 'bind':
      if (from && Array.isArray(data.files)) bind(from, data.files);
      event.waitUntil(checkKeep().then(() => manifest()).then(() => {}, () => {}));
      break;
    case 'mwh-keep':
      // the visitor's storage choice (Web/mwh-storage.js): on, the page made the data cache and this worker writes to it from now on; off,
      // the page is about to delete it, so this worker stops writing first (and says so: the page waits for the answer)
      event.waitUntil((async () => {
        if (data.on) await checkKeep();
        else { keepReady = Promise.resolve(); setKeeping(false); while (storeRunning) await sleep(20); }
        if (event.source) event.source.postMessage({ type: 'mwh-keep', on: keeping, id: data.id });
      })());
      break;
    case 'claim':
      event.waitUntil(claimUnlessBypassed(event.source));
      break;
    case 'prefetch': case 'prefetch-tier': case 'prefetch-late': case 'prefetch-file':
      // the stock page's loads: on demand, nothing loads before it is read. Two of them only mark time: 'prefetch-tier' (the
      // module is compiled) loads the list's measured start-up blocks, if it has them; 'prefetch-late' (the game is ready) ends
      // the start-up record
      if (!stats.ignored[data.type]) log(`NO_PREFETCH '${data.type}'${data.tier ? ' ' + data.tier : ''}: files load when they are read`);
      stats.ignored[data.type] = (stats.ignored[data.type] || 0) + 1;
      if (data.type === 'prefetch-tier' && startupPending) event.waitUntil(loadStartup('the module compiled').catch(() => {}));
      if (data.type === 'prefetch-late' && recording) log('STARTUP ' + JSON.stringify(startupRecord()));
      break;
    case 'mwh-startup-mark':
      // the game's first view is complete: the record so far is the start-up set's (and the record ends)
      if (recording) {
        recording = false;
        log('STARTUP ' + JSON.stringify(startupRecord()));
      }
      break;
    case 'stop':
      log(`STOP ${data.why || 'page'}: nothing was loading ahead for it`);
      break;
    case 'mwh-startup-plan?':
      // the cover asks what a start needs (the start-up set's bytes, and the share of them the engine needs before it is ready), before
      // the set is loading: its bar counts the module's download and then these (Web/mwh-cover.js)
      event.waitUntil(manifest().then((m) => {
        if (!m || !m.startup || !event.source) return;
        let total = 0;
        for (const [L, a, b] of startupSpans(m)) for (let i = a; i <= b; i++) total += blockSize(L, i);
        event.source.postMessage({ type: 'mwh-startup-plan', total, ready: m.startupReady });
      }, () => {}));
      break;
    case 'mwh-hello':
      // the game asks whether this worker prefetches (the stock worker never answers: the game then leaves every read to the engine)
      event.waitUntil(manifest().then((m) => {
        if (event.source) event.source.postMessage({ type: 'mwh-hello', prefetch: m ? 1 : 0, groups: m && m.groups ? m.groups.size : 0 });
      }, () => {}));
      break;
    case 'mwh-prefetch':
      if (event.source && Number.isSafeInteger(data.id) && !prefetchJobs.has(data.id)) {
        event.waitUntil(startPrefetch(data.id, data.spec, data.priority, event.source, typeof data.label === 'string' ? data.label : ''));
      }
      break;
    case 'mwh-prefetch-cancel':
      cancelPrefetch(data.id);
      break;
    default:
      break;   // 'mismatches', 'module-compiled': nothing to do here
  }
});

self.addEventListener('fetch', (event) => {
  const request = event.request;
  if (request.method !== 'GET' && request.method !== 'HEAD') return;
  const urlPath = request.url.split('?')[0];
  // the page's own HTTP cache probe (only-if-cached needs mode 'same-origin'): never answered here
  const isCacheProbe = request.mode === 'same-origin' && request.destination === '';
  if (isCacheProbe || urlPath.endsWith('/__ue/session')) return;
  if (urlPath === SCOPE + '__sw') {
    event.respondWith(manifest().then((m) => new Response(JSON.stringify({ ...stats, cache: CACHE, killed, files: m ? m.files.size : 0,
      base: m ? m.base : null, list: m ? m.id : null }), { headers: { 'Content-Type': 'application/json' } })));
    return;
  }
  if (request.mode === 'navigate') {
    manifestPromise = null;   // a new page load reads the current list (and prunes what no list names)
    if (isGamePage(request.url)) { recording = true; recordingSince = Date.now(); startupRead.clear(); startupOrder.length = 0; startupPending = true; }
    event.waitUntil(checkKeep().then(() => manifest()).then(prune).catch(() => {}));
    if (ISOLATE && isGamePage(request.url)) event.respondWith(fetch(request).then((r) => isolated(r, request)));
    return;
  }
  if (new URL(request.url).origin !== ORIGIN) return;
  // the fetch backend asks for <directory>//<name>: repeated slashes are folded before the lookup
  const url = urlPath.split('#')[0].replace(/([^:/])\/{2,}/g, '$1/');
  const ctx = { holds: [] };
  const done = deferred();
  event.waitUntil(done.promise);
  event.respondWith((async () => {
    const L = await layoutFor(url, event.clientId).catch(() => null);
    if (!L) return fetch(request).then((r) => isolated(r, request));
    return answer(L, request, ctx);
  })().finally(() => {
    // the event holds the worker until this read's blocks are stored (a browser stops a worker no event holds)
    const settle = () => { const n = ctx.holds.length; return Promise.allSettled(ctx.holds).then(() => (ctx.holds.length > n ? settle() : null)); };
    settle().then(done.resolve, done.resolve);
  }));
});

// for the unit test (Web/test_sw_ondemand.mjs): the pure parts and the counters
if (typeof self.__odExpose === 'function') self.__odExpose({ layoutOf, mapSpan, indexManifest, crc32, stats, prefetchBlocks });
