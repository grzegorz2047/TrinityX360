// SPDX-License-Identifier: MIT
// Fix 214 (tools/source-1.0.2/fixes/214-kinect-camera-smooth.patch, issue #93): the phone page's
// camera pictures drawn and encoded one at a time, with every wait bounded.
//   node tools/check-camera-picture-smooth.mjs <assembled tree>
// The page's own sendPicture (port/phone_camera_page.hpp) runs with fake video, canvas and fetch:
//  (a) withTimeout (latency.mjs): the value when it comes in time, the fallback after the time,
//      the timer cleared either way;
//  (b) three pictures at once: drawn and encoded in order, sequence numbers in order, the uploads
//      overlap (all three on their way before the first answers);
//  (c) a toBlob whose callback never comes (iOS under memory pressure, a throttled tab): that
//      picture fails after PICTURE_PACK_WAIT_MS, its slot comes back, and the next pictures go out
//      (before fix 214's bound the whole chain, and with it every slot, waited for good);
//  (d) an upload that never answers is aborted after PICTURE_UPLOAD_TIMEOUT_MS and counted as failed;
//  (e) a picture that waited skips the video frame the one before it already drew (no picture of the
//      same frame twice under a new number).
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {pathToFileURL} from 'node:url';

const tree = process.argv[2] || '.';
let failures = 0;
const check = async (what, fn) => {
  try { await fn(); } catch (e) { failures++; console.log('FAIL: ' + what + ': ' + e.message); }
};
const between = (text, open, close) => {
  const a = text.indexOf(open), b = text.indexOf(close, a);
  assert.ok(a >= 0 && b > a, 'no ' + open);
  return text.slice(a + open.length, b);
};
const header = fs.readFileSync(path.join(tree, 'port/phone_camera_page.hpp'), 'utf8');
const page = between(header, 'R"KINECTPAGE(', ')KINECTPAGE"');
const work = fs.mkdtempSync(path.join(os.tmpdir(), 'check-camera-picture-smooth-'));
fs.writeFileSync(path.join(work, 'latency.mjs'), between(header, 'R"LATENCYJS(', ')LATENCYJS"'));
const L = await import(pathToFileURL(path.join(work, 'latency.mjs')).href);
const sleep = ms => new Promise(done => setTimeout(done, ms));

// The page's sendPicture, as served, with its module-level state and the page's names given as fakes.
const start = page.indexOf('async function sendPicture() {');
assert.ok(start >= 0, 'sendPicture');
const source = page.slice(start, page.indexOf('\n}\n', start) + 3);
const names = ['showPictureNote', 'onConsole', 'paired', 'consoleKey', 'demo', 'stream', 'video', 'pictures',
  'pictureChoice', 'pictureCrop', 'pictureContext', 'pictureCanvas', 'packJpegPicture', 'packPicture', 'PICTURE_WIDTH',
  'PICTURE_HEIGHT', 'PICTURE_JPEG_QUALITY', 'withTimeout', 'PICTURE_PACK_WAIT_MS', 'PICTURE_UPLOAD_TIMEOUT_MS', 'fetch',
  'performance', 'PICTURE_STALLED'];
const build = new Function(...names,
  'let picturePackChain = Promise.resolve(), lastPictureDrawn = -1, lastPictureFrame = -1, lastNetworkMs = 0;\n' +
  source + '\nreturn {sendPicture, drawn: () => lastPictureDrawn};');

function rig({toBlob, fetchImpl, packWait = 40, uploadTimeout = 60}) {
  const log = [];
  const video = {currentTime: 1, readyState: 2, videoWidth: 640, videoHeight: 480};
  const pictures = {inFlight: 0, jpeg: true, sequence: 0, failed: 0, due: () => true, time() {}, answer() {}};
  const canvas = {toBlob: (done, type) => toBlob(done, type, log)};
  const context = {drawImage() { log.push('draw ' + video.currentTime); }, getImageData: () => ({data: new Uint8ClampedArray(4)})};
  const blob = n => ({type: 'image/jpeg', arrayBuffer: async () => new Uint8Array([n]).buffer});
  const api = build(() => {}, true, true, 'key', false, {}, video, pictures, {value: 'on'},
    () => ({x: 0, y: 0, width: 640, height: 480}), context, canvas,
    (bytes, w, h, sequence) => ({sequence}), (pixels, w, h, sequence) => ({sequence}), 160, 120, 0.7,
    L.withTimeout, packWait, uploadTimeout, (url, init) => fetchImpl(url, init, log), {now: () => Date.now()}, 'stalled');
  return {api, video, pictures, log, blob};
}

await check('(a) withTimeout', async () => {
  assert.equal(await L.withTimeout(Promise.resolve(7), 50, 'late'), 7);
  assert.equal(await L.withTimeout(new Promise(() => {}), 20, 'late'), 'late');
  assert.equal(await L.withTimeout(sleep(5).then(() => 'soon'), 200, 'late'), 'soon');
  assert.ok(L.PICTURE_PACK_WAIT_MS === 500 && L.PICTURE_UPLOAD_TIMEOUT_MS === 3000);
  assert.ok(page.includes("import {withTimeout, PICTURE_PACK_WAIT_MS, PICTURE_UPLOAD_TIMEOUT_MS} from './latency.mjs?v=119';  // fix 214"));
});

await check('(b) three at once: in order, uploads overlap', async () => {
  let open = 0, most = 0;
  const r = rig({
    // The camera moves on while a picture encodes.
    toBlob: (done, type, log) => setTimeout(() => {
      log.push('blob');
      r.video.currentTime++;
      done({type, arrayBuffer: async () => new ArrayBuffer(1)});
    }, 5),
    fetchImpl: async (url, init, log) => {
      log.push('post ' + init.body.sequence);
      open++; most = Math.max(most, open);
      await sleep(30);
      open--;
      return {status: 200};
    },
  });
  const sends = [];
  for (const t of [1, 2, 3]) { r.video.currentTime = t; sends.push(r.api.sendPicture()); }
  await Promise.all(sends);
  assert.deepEqual(r.log, ['draw 3', 'blob', 'post 1', 'draw 4', 'blob', 'post 2', 'draw 5', 'blob', 'post 3']);
  assert.equal(most, 3, 'all three uploads on their way at once');
  assert.equal(r.pictures.inFlight, 0);
  assert.equal(r.pictures.failed, 0);
});

await check('(c) a toBlob that never calls back', async () => {
  let calls = 0;
  const r = rig({
    toBlob: (done, type) => { if (++calls === 1) return; done({type, arrayBuffer: async () => new ArrayBuffer(1)}); },
    fetchImpl: async () => ({status: 200}),
  });
  const t0 = Date.now();
  await r.api.sendPicture();
  assert.ok(Date.now() - t0 >= 35 && Date.now() - t0 < 400, 'it fails after the pack wait, not never');
  assert.equal(r.pictures.failed, 1, 'the stalled one counted as failed');
  assert.equal(r.pictures.inFlight, 0, 'its slot came back');
  // Two more at once while the first toBlob still never answers: neither waits on it.
  r.video.currentTime = 2;
  const a = r.api.sendPicture();
  r.video.currentTime = 3;
  const b = r.api.sendPicture();
  r.video.currentTime = 4;
  await Promise.all([a, b]);
  assert.equal(r.pictures.failed, 1, 'later pictures go out');
  assert.equal(r.pictures.sequence, 1, 'one more picture (the second found frame 4 drawn already)');
  assert.equal(r.pictures.inFlight, 0);
});

await check('(d) an upload that never answers', async () => {
  const r = rig({
    toBlob: (done, type) => done({type, arrayBuffer: async () => new ArrayBuffer(1)}),
    fetchImpl: (url, init) => new Promise((done, fail) => init.signal.addEventListener('abort', () => fail(Error('aborted')))),
    uploadTimeout: 30,
  });
  const t0 = Date.now();
  await r.api.sendPicture();
  assert.ok(Date.now() - t0 >= 25 && Date.now() - t0 < 400, 'aborted after the upload timeout');
  assert.equal(r.pictures.failed, 1);
  assert.equal(r.pictures.inFlight, 0);
});

await check('(e) no picture of the same video frame twice', async () => {
  const r = rig({
    toBlob: (done, type) => setTimeout(() => done({type, arrayBuffer: async () => new ArrayBuffer(1)}), 10),
    fetchImpl: async () => ({status: 200}),
  });
  r.video.currentTime = 1;
  const a = r.api.sendPicture();
  r.video.currentTime = 2;
  const b = r.api.sendPicture();  // waits for the first, which draws frame 3
  r.video.currentTime = 3;
  await Promise.all([a, b]);
  assert.equal(r.api.drawn(), 3, 'the frame drawn is recorded');
  assert.equal(r.pictures.sequence, 1, 'the second skipped frame 3 (before fix 214: a second picture of it)');
  assert.equal(r.pictures.inFlight, 0);
  r.video.currentTime = 4;
  await r.api.sendPicture();
  assert.equal(r.pictures.sequence, 2, 'a new frame goes');
});

fs.rmSync(work, {recursive: true, force: true});
if (failures) {
  console.log(failures + ' failure(s)');
  process.exit(1);
}
console.log('check-camera-picture-smooth.mjs: ok');
