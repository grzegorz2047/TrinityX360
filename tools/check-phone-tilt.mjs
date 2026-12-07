// SPDX-License-Identifier: MIT
// Fix 308 (tools/source-1.0.2/fixes/308-phone-tilt.patch, issue #114): "Phone tilt correction" on the
// phone camera page. The phone's motion sensor gives the camera's pitch; the tracker takes it at
// calibration and turns the body and its place to level before the frame goes to the console.
//   node tools/check-phone-tilt.mjs <assembled tree>
//  (a) cameraPitch: the camera's pitch from DeviceOrientationEvent beta/gamma, front and back
//      camera, portrait and landscape; none for a phone lying flat or without a reading;
//  (b) a level camera, or the correction off, gives the same skeleton as before;
//  (c) a phone looking 15 degrees up: the body leans 15 degrees away from it without the
//      correction and stands straight with it; a step towards the phone keeps the hips' height;
//  (d) the pitch is taken at calibration only (the phone's shake does not move the body), a
//      re-centre takes it again, a calibration with too few readings corrects nothing;
//  (e) the page: an off-by-default choice in four languages, the sensor asked for from the Start
//      tap (iOS), the pitch handed to the tracker before each frame, only with the choice on.
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {execFileSync} from 'node:child_process';
import {fileURLToPath, pathToFileURL} from 'node:url';

const tree = process.argv[2] || '.';
const here = path.dirname(fileURLToPath(import.meta.url));
const fixtures = path.join(here, 'source-1.0.2', 'fixtures', 'kinect-1.0.2');
let failures = 0;
const check = (what, fn) => {
  try { fn(); } catch (e) { failures++; console.log('FAIL: ' + what + ': ' + e.message); }
};
const between = (text, open, close) => {
  const a = text.indexOf(open), b = text.indexOf(close, a);
  assert.ok(a >= 0 && b > a, 'no ' + open);
  return text.slice(a + open.length, b);
};
const trackerHeader = fs.readFileSync(path.join(tree, 'port/phone_camera_tracker.hpp'), 'utf8');
const pageHeader = fs.readFileSync(path.join(tree, 'port/phone_camera_page.hpp'), 'utf8');
const work = fs.mkdtempSync(path.join(os.tmpdir(), 'check-phone-tilt-'));
fs.writeFileSync(path.join(work, 'kinect_tracker.mjs'), between(trackerHeader, 'R"KINECTTRACKER(', ')KINECTTRACKER"'));
for (const name of ['pose.mjs', 'demo_body.mjs']) fs.copyFileSync(path.join(fixtures, name), path.join(work, name));
const T = await import(pathToFileURL(path.join(work, 'kinect_tracker.mjs')).href);
const D = await import(pathToFileURL(path.join(work, 'demo_body.mjs')).href);
assert.equal(typeof T.cameraPitch, 'function', 'kinect_tracker.mjs exports no cameraPitch');

// What a phone pitched `pitch` degrees up sees of a body standing `distance` in front of it (along
// the floor), its hips `rise` above the camera. The model's world landmarks follow the camera, so
// they turn with it. The demo body's depth is kept whole here (the fixture's 0.4 squash would be
// turned too), so the level and the pitched pictures differ by the pitch alone.
const R = Math.PI / 180;
let seed = 7;
const noise = size => { seed = (seed * 16807) % 2147483647; return (seed / 2147483647 - .5) * size; };
function observe(body, {distance = 2.5, rise = .6, pitch = 0, width = 640, height = 480, focal = 520, jitter = .002} = {}) {
  const s = Math.sin(pitch * R), c = Math.cos(pitch * R), world = [], image = [];
  for (let n = 0; n < 33; n++) {
    const [x, y, z] = body[n];
    // camera axes: up = y cos + z sin, towards the camera = -y sin + z cos
    world.push({x: x + noise(jitter), y: -(y * c + z * s + noise(jitter)), z: -(-y * s + z * c + noise(jitter)), visibility: .95});
    const up = rise + y, forward = distance - z;
    const depth = up * s + forward * c, high = up * c - forward * s;
    image.push({x: (width / 2 + focal * x / depth) / width + noise(jitter / 4),
      y: (height / 2 - focal * high / depth) / height + noise(jitter / 4), z: 0, visibility: .95});
  }
  return [world, image];
}
// A tracker calibrated over 1.5 s with the phone reading `reading` (a number, null, or a function of
// the frame number), then `frames` more frames; returns the last result.
function run({pitch = 0, reading = null, distance = 2.5, rise = .6, then = null, frames = 20} = {}) {
  const tracker = new T.KinectTracker();
  let t = 1000, n = 0, last;
  const read = () => typeof reading === 'function' ? reading(n) : reading;
  for (; t < 2500; t += 33, n++) {
    if (reading !== undefined) tracker.setPitch(read());
    last = tracker.update(...observe(D.STAND, {distance, rise, pitch}), t, 640, 480);
  }
  assert.ok(last.status.calibrated, 'not calibrated');
  for (let k = 0; k < frames; k++, t += 33, n++) {
    if (reading !== undefined) tracker.setPitch(read());
    const place = then ? then(k / Math.max(1, frames - 1)) : {distance, rise};
    last = tracker.update(...observe(D.STAND, {...place, pitch}), t, 640, 480);
  }
  return {tracker, last, t};
}
// The skeleton's spine (hips to shoulders), degrees back from upright (+: top towards the camera).
const lean = r => {
  const j = r.pose.joints, hip = j[0], top = j[2];
  return Math.atan2(top.z - hip.z, top.y - hip.y) / R;
};
const near = (a, b, within, what) => assert.ok(Math.abs(a - b) <= within, `${what}: ${a.toFixed(3)} vs ${b.toFixed(3)}`);

// (a) The pitch from the sensor.
check('cameraPitch', () => {
  near(T.cameraPitch(90, 0), 0, 1e-9, 'upright, front');
  near(T.cameraPitch(75, 0), 15, 1e-9, 'screen 15 up, front camera');
  near(T.cameraPitch(75, 0, 'environment'), -15, 1e-9, 'screen 15 up, back camera');
  near(T.cameraPitch(105, 0), -15, 1e-9, 'screen 15 down, front');
  near(T.cameraPitch(0, 75), 15, 1e-9, 'landscape, screen 15 up');
  near(T.cameraPitch(0, -75), 15, 1e-9, 'landscape the other way');
  near(T.cameraPitch(180, 75), -15, 1e-9, 'landscape, screen 15 down');
  near(T.cameraPitch(80, 30), Math.asin(Math.cos(80 * R) * Math.cos(30 * R)) / R, 1e-9, 'turned');
  assert.equal(Object.is(T.cameraPitch(90, 0), -0), false, 'no -0');
  assert.equal(T.cameraPitch(0, 0), null, 'lying flat');
  assert.equal(T.cameraPitch(45, 0), null, 'past MAX_PITCH');
  assert.equal(T.cameraPitch(null, 0), null, 'no reading');
  assert.equal(T.cameraPitch(90, undefined), null, 'no gamma');
  assert.equal(T.MAX_PITCH, 40);
});

// (b) A level camera: the correction on, at 0 degrees, or off gives the old skeleton.
check('level camera unchanged', () => {
  seed = 7; const off = run({reading: undefined});
  seed = 7; const none = run({reading: null});
  seed = 7; const zero = run({reading: 0});
  assert.equal(off.last.status.pitch, null);
  assert.equal(none.last.status.pitch, null);
  assert.equal(zero.last.status.pitch, 0);
  for (let n = 0; n < off.last.pose.joints.length; n++) for (const axis of ['x', 'y', 'z']) {
    assert.equal(none.last.pose.joints[n][axis], off.last.pose.joints[n][axis], `off ${n}${axis}`);
    near(zero.last.pose.joints[n][axis], off.last.pose.joints[n][axis], 1e-9, `zero ${n}${axis}`);
  }
  for (const key of ['x', 'y', 'distance']) near(zero.last.status.root[key], off.last.status.root[key], 1e-9, key);
});

// (c) A phone on the floor looking 15 degrees up at the player.
check('pitched camera straightened', () => {
  seed = 11; const level = run({pitch: 0});
  seed = 11; const raw = run({pitch: 15, reading: undefined});
  seed = 11; const fixed = run({pitch: 15, reading: 15});
  const l = lean(level.last), r = lean(raw.last), f = lean(fixed.last);
  assert.ok(Math.abs(r - l) > 10, `uncorrected lean ${r.toFixed(1)} vs level ${l.toFixed(1)}`);
  near(f, l, 2, 'corrected lean');
  assert.equal(fixed.last.status.pitch, 15);
  const top = res => res.last.pose.joints[3].y - res.last.pose.joints[0].y;
  near(top(fixed), top(level), .03, 'head height above the hips');
  console.log(`  15 degrees up: spine ${l.toFixed(1)} level, ${r.toFixed(1)} uncorrected, ${f.toFixed(1)} corrected`);
});
check('step towards a pitched camera', () => {
  const step = k => ({distance: 2.5 - .7 * k, rise: .6});
  seed = 13; const raw = run({pitch: 15, reading: undefined, then: step, frames: 40});
  seed = 13; const fixed = run({pitch: 15, reading: 15, then: step, frames: 40});
  seed = 13; const level = run({pitch: 0, then: step, frames: 40});
  near(level.last.status.root.y, 0, .03, 'level camera: hips height');
  assert.ok(Math.abs(raw.last.status.root.y) > .1, `uncorrected hips height ${raw.last.status.root.y.toFixed(3)}`);
  near(fixed.last.status.root.y, 0, .04, 'corrected hips height');
  near(fixed.last.status.root.distance, level.last.status.root.distance, .1, 'corrected distance');
  console.log(`  step to 1.8 m: hips moved up ${raw.last.status.root.y.toFixed(2)} m uncorrected, ${fixed.last.status.root.y.toFixed(2)} m corrected; ` +
    `distance ${fixed.last.status.root.distance.toFixed(2)} (level ${level.last.status.root.distance.toFixed(2)})`);
});

// (d) Taken at calibration only.
check('pitch latched at calibration', () => {
  seed = 17; const steady = run({pitch: 15, reading: 15});
  seed = 17; const shaken = run({pitch: 15, reading: n => n < 46 ? 15 : 15 + 8 * Math.sin(n)});
  for (let n = 0; n < steady.last.pose.joints.length; n++) for (const axis of ['x', 'y', 'z'])
    near(shaken.last.pose.joints[n][axis], steady.last.pose.joints[n][axis], 1e-9, `shaken ${n}${axis}`);
  // Out of range or nonsense readings are dropped.
  const tracker = new T.KinectTracker();
  tracker.setPitch(55); assert.equal(tracker.pitchNow, null);
  tracker.setPitch(NaN); assert.equal(tracker.pitchNow, null);
  tracker.setPitch(-12); assert.equal(tracker.pitchNow, -12);
});
check('re-centre takes the pitch again', () => {
  seed = 19;
  const {tracker, t: t0} = run({pitch: 15, reading: 15});
  assert.equal(tracker.status('tracking').pitch, 15);
  tracker.resetCalibration('recentre');
  assert.equal(tracker.status('calibrating').pitch, null);
  let t = t0, last;
  for (; t < t0 + 1600; t += 33) { tracker.setPitch(9); last = tracker.update(...observe(D.STAND, {pitch: 9}), t, 640, 480); }
  assert.ok(last.status.calibrated);
  assert.equal(last.status.pitch, 9);
});
check('too few readings: no correction', () => {
  seed = 23; const sparse = run({pitch: 15, reading: n => n % 3 === 0 ? 15 : null});
  assert.equal(sparse.last.status.pitch, null);
  seed = 23; const half = run({pitch: 15, reading: n => n % 2 === 0 ? 15 : null});
  assert.equal(half.last.status.pitch, 15);
});

// (e) The page. Checks after an answer (iOS's permission is a promise) run once it is in.
const pending = [];
function await_(fn) { pending.push(fn); }
const page = between(pageHeader, 'R"KINECTPAGE(', ')KINECTPAGE"');
const script = between(page, '<script type="module">', '</script>');
check('page script parses', () => {
  const file = path.join(work, 'page-script.mjs');
  fs.writeFileSync(file, script);
  execFileSync(process.execPath, ['--check', file], {stdio: 'pipe'});
});
check('page choice and words', () => {
  assert.ok(page.includes('<select id="tilt"><option value="off" data-t="tilt_off" selected></option><option value="on" data-t="tilt_on"></option></select>'), 'tilt select, off by default');
  const text = JSON.parse(between(script, 'const TEXT = ', ';\n'));
  for (const lang of ['en', 'pt', 'es', 'pl']) for (const key of ['tilt_label', 'tilt_off', 'tilt_on', 'tilt_note', 'tilt_none'])
    assert.ok(typeof text[lang]?.[key] === 'string' && text[lang][key].length > 1, `${lang}.${key}`);
  for (const lang of ['en', 'pt', 'es', 'pl']) assert.ok(text[lang].tilt_note.includes('{0}'), `${lang}.tilt_note {0}`);
  assert.ok(script.includes("import {cameraPitch} from './kinect_tracker.mjs?v=kinect106';"));
  assert.ok(script.includes("start.onclick = () => { askOrientation(); startCamera(true); };"), 'asked from the Start tap, before the camera');
  const feed = script.indexOf('tracker.setPitch(currentPitch(capturedAt));');
  assert.ok(feed > 0 && feed < script.indexOf('tracked = tracker.update(seen.world'), 'pitch before each frame');
  assert.ok(script.indexOf("const tilt = $('tilt');") < script.indexOf('// fix 308 begin'));
  assert.ok(script.includes("T('tilt_note', Math.round(s.pitch))") && script.includes("T('tilt_none')"));
});
check('page sensor handling', () => {
  const block = between(script, '// fix 308 begin', '// fix 308 end');
  const make = ({ios = false, answer = 'granted', stored = null, sensor = true} = {}) => {
    const log = [], listeners = [], storage = new Map(stored ? [['ps5x360-kinect-tilt', stored]] : []);
    const DeviceOrientationEvent = sensor ? function () {} : undefined;
    if (ios) DeviceOrientationEvent.requestPermission = () => { log.push('ask'); return Promise.resolve(answer); };
    const window = {DeviceOrientationEvent, addEventListener: (type, fn) => { log.push('listen ' + type); listeners.push(fn); }};
    let clock = 0;
    const env = {
      tilt: {value: 'off', onchange: null}, cameraChoice: {value: 'user'}, window, log,
      localStorage: {getItem: k => storage.get(k) ?? null, setItem: (k, v) => storage.set(k, String(v))},
      performance: {now: () => clock}, cameraPitch: T.cameraPitch,
      tracker: {resetCalibration: cause => log.push('reset ' + cause)}, gestures: {reset() {}},
    };
    const api = new Function(...Object.keys(env), block + '\nreturn {askOrientation, currentPitch};')(...Object.values(env));
    return {env, log, ...api, fire: e => listeners.forEach(f => f(e)), setClock: c => { clock = c; }};
  };
  // Off by default: nothing asked, nothing read, no pitch.
  let p = make();
  p.askOrientation();
  assert.deepEqual(p.log, []);
  assert.equal(p.currentPitch(0), null);
  // On (remembered), Android-style: listening from the start, pitch from the latest reading.
  p = make({stored: 'on'});
  assert.equal(p.env.tilt.value, 'on');
  assert.deepEqual(p.log, ['listen deviceorientation']);
  p.setClock(100); p.fire({beta: 75, gamma: 0});
  near(p.currentPitch(500), 15, 1e-9, 'reading');
  assert.equal(p.currentPitch(1200), null, 'reading over a second old');
  p.env.cameraChoice.value = 'environment';
  near(p.currentPitch(500), -15, 1e-9, 'back camera');
  // iOS: nothing until the tap; the tap asks, a yes listens, a no does not.
  const yes = make({ios: true, stored: 'on'});
  assert.deepEqual(yes.log, []);
  yes.askOrientation();
  await_(() => assert.deepEqual(yes.log, ['ask', 'listen deviceorientation']));
  const no = make({ios: true, stored: 'on', answer: 'denied'});
  no.askOrientation();
  await_(() => assert.deepEqual(no.log, ['ask']));
  // Switching it on remembers it and starts a new calibration.
  p = make();
  p.env.tilt.value = 'on'; p.env.tilt.onchange();
  assert.equal(p.env.localStorage.getItem('ps5x360-kinect-tilt'), 'on');
  assert.deepEqual(p.log, ['listen deviceorientation', 'reset tilt']);
  // No sensor at all: nothing breaks.
  p = make({sensor: false, stored: 'on'});
  p.askOrientation();
  assert.equal(p.currentPitch(0), null);
});
await new Promise(resolve => setTimeout(resolve, 0));
for (const fn of pending) check('page sensor handling (after the answer)', fn);

if (failures) { console.log(`${failures} failure(s)`); process.exit(1); }
console.log('check-phone-tilt: all passed');
