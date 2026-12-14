// SPDX-License-Identifier: MIT
// Fix 307 (#114): the phone camera page keeps one pose model (MediaPipe PoseLandmarker) at a time.
// node tools/check-pose-model-close.mjs <assembled tree>
//  (a) loadModel as the page has it (between "fix 307 begin" and "fix 307 end"), with a stand-in
//      PoseLandmarker: the same quality again gives the loaded model without a new one; another
//      quality closes the loaded model before the next is created, so one is open at a time;
//      Fast, Balanced, Precise and back leave one open; a GPU refusal falls back to the
//      processor with nothing left open; both refused: the error, nothing open, and the next
//      try loads; a close that throws does not stop the change; a change while the camera runs
//      is refused and the model in use stays open;
//  (b) the page: no model cache left (models.get/set/has), detect() asks the one loaded model and
//      none gives no frame, the quality choice stays locked while the camera runs, and the
//      model is only loaded by startCamera.
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';

const tree = process.argv[2];
if (!tree) throw Error('usage: node check-pose-model-close.mjs <tree>');
const header = fs.readFileSync(path.join(tree, 'port/phone_camera_page.hpp'), 'utf8');
const between = (text, open, close) => {
  const a = text.indexOf(open), b = text.indexOf(close, a);
  assert.ok(a >= 0 && b > a, 'found ' + open);
  return text.slice(a + open.length, b);
};
const page = between(header, 'R"KINECTPAGE(', ')KINECTPAGE"');
let failures = 0;
const check = async (what, fn) => {
  try { await fn(); } catch (e) { failures++; console.log('FAIL: ' + what + ': ' + e.message); }
};

// (a) The page's own loadModel, run with a stand-in for the MediaPipe bundle.
const block = between(page, '// fix 307 begin', '// fix 307 end');
const IMPORT = "await import(VISION + '/vision_bundle.mjs')";
assert.equal(block.split(IMPORT).length, 2, 'loadModel imports the bundle once');
function makePage({refuse = () => false} = {}) {
  const log = [];
  const open = new Set();
  let serial = 0;
  class PoseLandmarker {
    static async createFromOptions(files, options) {
      const name = /pose_landmarker_(\w+)\.task/.exec(options.baseOptions.modelAssetPath)[1];
      const delegate = options.baseOptions.delegate;
      if (refuse(name, delegate)) { log.push('refuse ' + name + ' ' + delegate); throw Error(delegate + ' refused'); }
      const model = {id: ++serial, name, delegate, closeThrows: false,
        close() { log.push('close ' + name); open.delete(this); if (this.closeThrows) throw Error('close failed'); },
        detectForVideo() { if (!open.has(this)) throw Error('closed model used'); return {worldLandmarks: [], landmarks: []}; }};
      open.add(model);
      log.push('create ' + name + ' ' + delegate);
      return model;
    }
  }
  const FilesetResolver = {forVisionTasks: async () => ({})};
  const env = {active: false};
  const source = block.replace(IMPORT, 'await vision()');
  const make = new Function('vision', 'env', 'VISION',
    `let active = false; Object.defineProperty(env, 'active', {set(v) { active = v; }, get() { return active; }});
     ${source}
     return {loadModel, current: () => poseModel};`);
  const api = make(async () => ({PoseLandmarker, FilesetResolver}), env, 'https://cdn.example/vision');
  return {...api, log, open, env};
}

await check('the same quality again: no new model', async () => {
  const p = makePage();
  const a = await p.loadModel('full');
  const b = await p.loadModel('full');
  assert.equal(a, b);
  assert.deepEqual(p.log, ['create full GPU']);
  assert.equal(p.open.size, 1);
  assert.equal(p.current().name, 'full');
});
await check('another quality: the loaded model closes before the next is created', async () => {
  const p = makePage();
  await p.loadModel('full');
  await p.loadModel('lite');
  assert.deepEqual(p.log, ['create full GPU', 'close full', 'create lite GPU']);
  assert.equal(p.open.size, 1);
  assert.equal([...p.open][0].name, 'lite');
});
await check('Fast, Balanced, Precise and back: one model open', async () => {
  const p = makePage();
  for (const name of ['lite', 'full', 'heavy', 'full', 'lite']) {
    const loaded = await p.loadModel(name);
    assert.equal(loaded.name, name);
    assert.equal(p.open.size, 1, 'open after ' + name);
    assert.equal(loaded.model.detectForVideo().landmarks.length, 0);
  }
  assert.equal(p.log.filter(l => l.startsWith('create')).length, 5);
  assert.equal(p.log.filter(l => l.startsWith('close')).length, 4);
});
await check('a GPU refusal: the processor, nothing else open', async () => {
  const p = makePage({refuse: (name, delegate) => delegate === 'GPU'});
  const loaded = await p.loadModel('heavy');
  assert.equal(loaded.delegate, 'CPU');
  assert.equal(p.open.size, 1);
});
await check('both refused: the error, nothing open, the next try loads', async () => {
  let refuse = true;
  const p = makePage({refuse: () => refuse});
  await p.loadModel('full').catch(() => {});
  refuse = false;
  await p.loadModel('full').catch(() => {});  // loaded now
  assert.equal(p.open.size, 1);
  refuse = true;
  await assert.rejects(p.loadModel('heavy'), /refused/);
  assert.equal(p.open.size, 0, 'the old one closed, the new one refused');
  assert.equal(p.current(), null);
  refuse = false;
  assert.equal((await p.loadModel('heavy')).name, 'heavy');
  assert.equal(p.open.size, 1);
});
await check('a close that throws does not stop the change', async () => {
  const p = makePage();
  const first = await p.loadModel('full');
  first.model.closeThrows = true;
  const next = await p.loadModel('lite');
  assert.equal(next.name, 'lite');
  assert.equal(p.open.size, 1);
});
await check('no change while the camera runs: the model in use stays open', async () => {
  const p = makePage();
  const inUse = await p.loadModel('full');
  p.env.active = true;
  assert.equal(await p.loadModel('full'), inUse, 'the same quality is fine');
  await assert.rejects(p.loadModel('lite'), /camera runs/);
  assert.equal(p.current(), inUse);
  assert.ok(p.open.has(inUse.model));
  assert.equal(inUse.model.detectForVideo().landmarks.length, 0);
});

// (b) The page around it.
await check('no model cache left', () => {
  assert.ok(!/\bmodels\.(get|set|has)\(/.test(page), 'models.get/set/has');
  assert.ok(!/\bmodels = new Map\(\)/.test(page), 'models = new Map()');
});
await check('detect() asks the one loaded model', () => {
  const detect = between(page, 'async function detect(now) {', '\n}\n');
  assert.ok(detect.includes('if (!poseModel) return null;  // fix 307'));
  assert.ok(detect.includes('poseModel.model.detectForVideo(video, now)'));
  // no await between the check and the call: the model cannot close in between
  const call = detect.slice(detect.indexOf('if (!poseModel)'), detect.indexOf('detectForVideo'));
  assert.ok(!call.includes('await'), 'nothing awaited before detectForVideo');
});
await check('the quality choice is locked while the camera runs', () => {
  assert.ok(page.includes('cameraChoice.disabled = quality.disabled = true;'), 'locked at start');
  assert.ok(page.includes('cameraChoice.disabled = quality.disabled = active;'), 'unlocked only when stopped');
});
await check('only startCamera loads a model', () => {
  const calls = page.split('await loadModel(').length - 1;
  assert.equal(calls, 1);
  const start = between(page, 'async function startCamera(fromTap) {', '\n}\n');
  assert.ok(start.includes('const loaded = await loadModel(quality.value);'));
  assert.ok(start.indexOf('if (busy || active) return;') < start.indexOf('await loadModel('));
});

if (failures) { console.log(failures + ' failure(s)'); process.exit(1); }
console.log('check-pose-model-close: all passed');
