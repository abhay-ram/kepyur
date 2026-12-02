// Hosts kepyur.wasm (web/kepyur_web.cpp). Its main thread serves libusb's proxied WebUSB calls and the stream's
// bulk-IN reads; it never blocks.
// Page -> worker: {t:'cmd', text}, {t:'canvas', canvas} (the video's OffscreenCanvas, once: frames are drawn here).
// Worker -> page: {t:'ready'}, {t:'fatal', msg}, {t:'ev', json}, {t:'painted', n, ms} (each second), {t:'log', text}.
import createKepyur from './kepyur.js';

const queue = [];
let mod = null;
const handle = (m) => {
  if (m.t === 'cmd') {
    const p = mod.stringToNewUTF8(m.text);
    mod._kp_cmd(p);
    mod._free(p);
  } else if (m.t === 'canvas') {
    video.canvas = m.canvas;
    video.ctx = m.canvas.getContext('2d', { alpha: false, desynchronized: true });
  }
};

// The video: each frame (RGBA in the wasm heap, malloc'd by on_frame) drawn on the page's canvas, then freed and
// acked with how long it took from the decoder (Radio::note_display). The heap is shared memory, which ImageData
// cannot wrap: one copy into an ImageData kept per frame size.
const video = { canvas: null, ctx: null, img: null, n: 0, ms: 0, since: 0 };
function onFrame(p, w, h, ts) {
  let shown = 0;
  try {
    if (video.ctx) {
      if (video.canvas.width !== w || video.canvas.height !== h) {
        video.canvas.width = w;
        video.canvas.height = h;
      }
      if (!video.img || video.img.width !== w || video.img.height !== h) video.img = new ImageData(w, h);
      video.img.data.set(bulk.M.HEAPU8.subarray(p, p + w * h * 4));
      video.ctx.putImageData(video.img, 0, 0);
      shown = Math.max(Date.now() - ts, 0.01);
      video.n++;
      video.ms += shown;
    }
  } finally {
    bulk.M._free(p);
    bulk.M._kp_frame_ack(shown);
  }
  const now = performance.now();
  if (now - video.since > 1000) {
    self.postMessage({ t: 'painted', n: video.n, ms: video.n ? video.ms / video.n : 0 });
    video.n = 0;
    video.ms = 0;
    video.since = now;
  }
}
self.onmessage = ({ data }) => (mod ? handle(data) : queue.push(data));

// The stream's bulk-IN reader (wifi-sdr src/bulkin_js.h has the contract): `depth` transferIn() on EP 4 always in
// flight; each completion goes to the next ring slot in the wasm heap, flagged with an atomic the stream thread
// waits on, and the next transferIn is submitted at once.
const ADAPTERS = [[0x2357, 0x0115], [0x2357, 0x012d], [0x2357, 0x0138], [0x0bda, 0xb812]];
const bulk = { gen: 0, inflight: 0, M: null };
const openedAdapter = async () =>
  (await navigator.usb.getDevices()).find((d) => d.opened && ADAPTERS.some(([v, p]) => d.vendorId === v && d.productId === p));
// Each transferIn gets its ring slot when it is submitted, not when it completes: USB delivers a bulk pipe's data
// in submission order, but WebUSB does not promise its promises resolve in that order. Chrome on Windows resolves
// some out of order; slots taken at completion then swapped 16 KiB pieces of the stream (framing faults a few
// hundred banks in, sample data where a packet header belongs). Where completions are in order (Linux, macOS) the
// slots are the same as before.
function wsdrBulkStart(ctl, done, len, status, buf, ring, depth, slot) {
  const gen = ++bulk.gen;
  const H32 = bulk.M.HEAP32, U8 = bulk.M.HEAPU8;
  let n = 0;          // transfers submitted (the next one's slot is n % ring)
  let lastDone = -1;  // the highest submission index completed so far
  let swapped = 0, swapLog = performance.now();
  const put = (k, bytes, st) => {
    if (bytes) U8.set(bytes, buf + k * slot);
    H32[(len >> 2) + k] = bytes ? bytes.length : 0;
    H32[(status >> 2) + k] = st;
    Atomics.store(H32, (done >> 2) + k, 1);
    Atomics.notify(H32, (done >> 2) + k);
  };
  (async () => {
    const dev = await openedAdapter();
    if (gen !== bulk.gen) return;
    if (!dev) return put(n++ % ring, null, 1);
    const submit = () => {
      const i = n++, k = i % ring;
      bulk.inflight++;
      dev.transferIn(4, slot).then((r) => {
        bulk.inflight--;
        if (gen !== bulk.gen) return;
        if (i < lastDone) swapped++;
        else lastDone = i;
        put(k, new Uint8Array(r.data.buffer, r.data.byteOffset, r.data.byteLength), r.status === 'ok' ? 0 : 1);
        if (swapped && performance.now() - swapLog > 2000) {
          self.postMessage({ t: 'log', text: `bulk-IN: ${swapped} transfers completed out of order (kept in order)` });
          swapped = 0;
          swapLog = performance.now();
        }
        submit();
      }, (e) => {
        bulk.inflight--;
        if (gen !== bulk.gen) return;
        self.postMessage({ t: 'log', text: `bulk-IN: ${e}` });
        put(k, null, 1);
      });
    };
    for (let j = 0; j < depth; j++) submit();
  })();
}
function wsdrBulkStop(ctl) {
  const gen = ++bulk.gen; // completions of the old run are ignored from here on
  const H32 = bulk.M.HEAP32;
  (async () => {
    const dev = await openedAdapter();
    if (dev && bulk.inflight > 0) {
      try { // WebUSB cannot cancel a transfer: releasing the interface aborts every pending one
        await dev.releaseInterface(0);
        await dev.claimInterface(0);
      } catch (e) {
        self.postMessage({ t: 'log', text: `bulk-IN abort: ${e}` });
      }
    }
    const t0 = performance.now();
    while (bulk.inflight > 0 && performance.now() - t0 < 800) await new Promise((r) => setTimeout(r, 1));
    if (gen !== bulk.gen) return;
    Atomics.store(H32, ctl >> 2, 1);
    Atomics.notify(H32, ctl >> 2);
  })();
}

try {
  const m = await createKepyur({
    wsdrBulkStart,
    wsdrBulkStop,
    onEvent: (json) => self.postMessage({ t: 'ev', json }),
    onFrame,
    print: (text) => self.postMessage({ t: 'log', text }),
    printErr: (text) => self.postMessage({ t: 'log', text }),
  });
  bulk.M = m;
  m._kp_init();
  mod = m;
  self.postMessage({ t: 'ready' });
  for (const q of queue.splice(0)) handle(q);
} catch (e) {
  self.postMessage({ t: 'fatal', msg: String(e?.message ?? e) });
}
