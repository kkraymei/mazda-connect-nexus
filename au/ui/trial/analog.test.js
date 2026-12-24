// SPDX-License-Identifier: AGPL-3.0-or-later
// The ring gauge (ui/design/analog.html) on the trial's data: the page's own script with a stub canvas,
// a stub /live.json and a clock the test moves. The canvas knows only what Opera 12 has, so a newer
// call (setLineDash, ellipse, ...) fails here and not on the car.
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

const html = fs.readFileSync(path.join(__dirname, '../design/analog.html'), 'utf8').replace(/\r\n/g, '\n');
const code = /<canvas id="c"[^>]*><\/canvas>\n<script>\n([\s\S]*?)<\/script>/.exec(html)[1];
const PLAIN = ['save', 'restore', 'translate', 'scale', 'beginPath', 'closePath', 'moveTo', 'lineTo', 'arc',
  'rect', 'clip', 'fill', 'stroke', 'fillRect', 'strokeRect', 'clearRect', 'fillText', 'drawImage', 'putImageData'];

// opts: covers (window.gaugeCovers), readPixels (what getImageData does), latency (ms, a function), search, epoch.
function gauge(opts = {}) {
  const state = { now: (opts.epoch || 1000) * 1000, timers: [], ops: [], messages: [], images: [], serve: () => null };
  let id = 0;
  const store = state.store = opts.store || {};
  const setTimeout = (run, ms) => { state.timers.push({ at: state.now + ms, id: ++id, run }); return id; };
  const clearTimeout = (n) => { state.timers = state.timers.filter((t) => t.id !== n); };
  function canvas(main) {
    const ctx = {
      measureText: (s) => ({ width: 8 * s.length }),
      getImageData: opts.readPixels || ((x, y, w, h) => ({ data: new Uint8ClampedArray(4 * w * h) })),
    };
    for (const name of PLAIN) ctx[name] = main ? (...a) => { state.ops.push([name, ...a]); } : () => {};
    return { width: 0, height: 0, getContext: () => ctx };
  }
  const main = canvas(true);
  function XMLHttpRequest() {
    let dead = false;
    this.open = () => {};
    this.abort = () => { dead = true; };
    this.send = () => setTimeout(() => {
      if (dead) return;
      this.readyState = 4; this.responseText = state.serve(state.now / 1000);
      this.status = this.responseText === null ? 0 : 200;
      this.onreadystatechange();
    }, opts.latency ? opts.latency() : 20);
  }
  function Image() { state.images.push(this); }
  const window = {
    opera: {}, CPHUD: Object.assign({ parkTrial: true }, opts.cphud), gaugeCovers: opts.covers, Image, setTimeout, clearTimeout,
    location: { search: opts.search || '' }, localStorage: { getItem: (k) => (k in store ? store[k] : null), setItem: (k, v) => { store[k] = String(v); } },
    parent: { postMessage: (m) => state.messages.push(m) },
    addEventListener: (_, handler) => { state.message = handler; },
  };
  const document = {
    body: { style: {} }, getElementById: () => main, createElement: () => canvas(false),
    addEventListener() {},
  };
  class Clock extends Date { static now() { return state.now; } }
  vm.runInNewContext(code, { window, document, XMLHttpRequest, Image, Date: Clock });
  state.key = (k) => state.message({ source: window.parent, data: 'cphud:key:' + k });
  state.run = (seconds) => {
    const end = state.now + seconds * 1000;
    for (;;) {
      state.timers.sort((a, b) => a.at - b.at || a.id - b.id);
      if (!state.timers.length || state.timers[0].at > end) break;
      const t = state.timers.shift();
      state.now = Math.max(state.now, t.at); t.run();
    }
    state.now = end;
  };
  return state;
}
function snapshot(ts, values) {
  return JSON.stringify({ ts: Math.floor(ts), live: true, parked: false, values: Object.assign({
    'com.jci.vbs.bcm.CarSpeedResp': 10000, 'com.jci.vbs.vdt.EngAout_N_Actl': 350, 'trial.FuelMlH': 1404,
  }, values) });
}
// The two curves as last drawn: for each, its separate pieces as lists of points. Anything the panel
// strokes lies inside its own two bands (x 238-534; rpm y 417-435, fuel y 441-459).
function curves(ops) {
  const inside = (o) => o[1] >= 238 && o[1] <= 534 && o[2] >= 417 && o[2] <= 459;
  const drawn = []; let pieces = [], other = false;
  for (const o of ops) {
    if (o[0] === 'beginPath') { pieces = []; other = false; }
    else if (o[0] === 'moveTo') { if (inside(o)) pieces.push([[o[1], o[2]]]); else other = true; }
    else if (o[0] === 'lineTo') { if (inside(o) && pieces.length) pieces[pieces.length - 1].push([o[1], o[2]]); else other = true; }
    else if (o[0] === 'arc') other = true;
    else if (o[0] === 'stroke' && pieces.length && !other) drawn.push(pieces);
  }
  return drawn.slice(-2);
}
function last(state, seconds) { state.ops.length = 0; state.run(seconds); return curves(state.ops); }

module.exports = { gauge, curves, snapshot };
if (require.main !== module && !process.env.NODE_TEST_CONTEXT) return;

test('nothing is drawn before the car\'s data is there', () => {
  const g = gauge();
  g.run(3);
  assert.equal(g.ops.length, 0);
  assert.deepEqual(g.messages, []);
});

test('trace: standing still, one new snapshot a second and slow polls still give one unbroken curve', () => {
  // Same values: live.json changes with its whole-second ts only. Polls 500 ms after the last answer.
  let n = 0;
  const g = gauge({ latency: () => [20, 180, 60, 320, 40][n++ % 5] });
  g.serve = (now) => snapshot(now);
  g.run(40);
  const [rpm, flow] = last(g, 2);
  assert.equal(rpm.length, 1, 'rpm in one piece');
  assert.equal(flow.length, 1, 'fuel in one piece');
  assert.ok(rpm[0].length > 20 && rpm[0][0][0] < 248, 'and over the whole 30 s');
});

test('trace: data lost for over 3 s leaves a gap', () => {
  const g = gauge();
  g.serve = (now) => (now > 1010 && now < 1015 ? null : snapshot(now));
  g.run(20);
  const [rpm, flow] = last(g, 2);
  assert.equal(rpm.length, 2);
  assert.equal(flow.length, 2);
  assert.ok(g.messages.includes('cphud:exit'));
});

test('trace: no fuel reading leaves a gap in the fuel curve only', () => {
  const g = gauge();
  g.serve = (now) => (now > 1008 && now < 1012 ? snapshot(now, { 'trial.FuelMlH': null }) : snapshot(now));
  g.run(20);
  const [rpm, flow] = last(g, 2);
  assert.equal(rpm.length, 1);
  assert.equal(flow.length, 2);
});

test('trace: the rpm curve is full height at 4500 and stays inside the panel above that', () => {
  for (const [rpm, y] of [[2250, 426], [4500, 417], [6500, 417]]) {
    const g = gauge();
    g.serve = (now) => snapshot(now, { 'com.jci.vbs.vdt.EngAout_N_Actl': rpm / 2 });
    g.run(5);
    const [curve] = last(g, 2);
    assert.ok(curve[0].every((p) => p[1] === y), rpm + ' rpm');
  }
});

test('trace: the unit\'s clock set back or forward starts it afresh, and it keeps up after', () => {
  for (const jump of [-3600, 3600]) {
    const g = gauge({ epoch: 100000 });
    g.serve = (now) => snapshot(now);
    g.run(20); g.now += jump * 1000;
    for (const t of g.timers) t.at += jump * 1000;       // timers run on; only the wall clock jumped
    g.run(10);
    const [rpm] = last(g, 2);
    assert.equal(rpm.length, 1);
    assert.ok(rpm[0][0][0] > 350, 'only what came after the jump');
  }
});

test('covers: drawn once decoded; unreadable pixels leave the gauge without one', () => {
  const covers = { fc: 'data:fc', fd: 'data:fd' };
  for (const readPixels of [undefined, () => { throw new Error('SECURITY_ERR'); }]) {
    const g = gauge({ covers, readPixels });
    g.serve = (now) => snapshot(now);
    g.run(3);
    assert.equal(g.images.length, 1, 'only the chosen design is decoded');
    assert.doesNotThrow(() => g.images[0].onload());
    assert.equal(curves((g.ops.length = 0, g.run(2), g.ops)).length, 2, 'the page goes on');
  }
});

test('covers: a PNG cover (cut on the computer) is drawn as it is, with no pixel work on the unit', () => {
  // Run 074: cutting a JPEG in the page took the car 1814 ms and the overlay closed the gauge.
  for (const design of ['fc', 'fd']) {
    const covers = { fc: 'data:image/png;base64,FC', fd: 'data:image/png;base64,FD' };
    const g = gauge({ covers, search: design === 'fd' ? '?d=fd' : '', readPixels: () => { throw new Error('no pixel work wanted'); } });
    g.serve = (now) => snapshot(now);
    g.run(3);
    assert.equal(g.images.length, 1, 'only the chosen design is decoded');
    const img = g.images[0];
    g.ops.length = 0;
    img.onload();
    // readPixels throws: had the page cut the picture itself, the trace would say 'failed'.
    assert.match(String(g.images[1] && g.images[1].src), new RegExp('^/trial-cover-' + design + '-ok-'), design + ': used as it is');
    assert.ok(g.ops.some((o) => o[0] === 'drawImage' && o[2] === 0 && o[3] === 0), design + ': the gauge is drawn again with it');
    assert.equal(curves((g.ops.length = 0, g.run(2), g.ops)).length, 2, 'the page goes on');
  }
});

test('i-stop: the green mark takes the rpm number\'s place in both designs, no longer on the battery dial', () => {
  for (const search of ['', '?d=fd']) {
    const g = gauge({ search });
    let v = { 'com.jci.vbs.bcm.CarSpeedResp': 10000 + 100 * 30, 'com.jci.vbs.vdt.EngAout_N_Actl': 900, 'com.jci.vbs.eem.iStpReady_Rq': 1,
      'smdb.vdm_vdt_current_data.Battery_StateOfCharge': 150, 'smdb.vdm_vdt_current_data.TransmChangeLeverPosition': 4 };
    g.serve = (now) => snapshot(now, v);
    g.run(4);                                                     // driving: approached
    v = Object.assign({}, v, { 'com.jci.vbs.bcm.CarSpeedResp': 10000, 'com.jci.vbs.vdt.EngAout_N_Actl': 0 });
    g.ops.length = 0; g.run(3);                                   // standing, engine stopped, i-stop ready
    const marks = g.ops.filter((o) => o[0] === 'fillText' && o[1] === 'i-stop');
    assert.ok(marks.length, search + ': mark drawn');
    for (const m of marks) assert.ok(Math.abs(m[2] - 420) < 1 && Math.abs(m[3] - 241.55) < 1, search + ': at the tachometer centre, not ' + m.slice(2, 4));
    assert.ok(!g.ops.some((o) => o[0] === 'fillText' && o[1] === '0' && Math.abs(o[2] - 420) < 1 && Math.abs(o[3] - 240) < 1), 'no 0 rpm under it');
    // [2026-12-24] User: smaller, clear of the 0-9 figures (centres at r 92) and of the heading digits below:
    // r = 62, its right-hand tip at x 482. The old size (r 100, tip at 520) covered the figures.
    assert.ok(g.ops.some((o) => o[0] === 'moveTo' && Math.abs(o[1] - 482) < 0.01 && Math.abs(o[2] - 240) < 0.01), search + ': hexagon r 62');
    assert.ok(!g.ops.some((o) => o[0] === 'moveTo' && Math.abs(o[1] - 520) < 0.01 && Math.abs(o[2] - 240) < 0.01), search + ': not the old r 100');
    v = Object.assign({}, v, { 'com.jci.vbs.vdt.EngAout_N_Actl': 380 });
    g.ops.length = 0; g.run(3);                                   // engine restarts: the number is back
    assert.ok(g.ops.some((o) => o[0] === 'fillText' && o[1] === '760' && Math.abs(o[2] - 420) < 1), search + ': rpm back');
  }
});

test('pace strip: stop, slow, normal and racing, with a margin at each limit; off in settings', () => {
  const lit = (g) => { const n = g.ops.filter((o) => o[0] === 'fillText' && /^(STOP|SLOW|NORMAL|RACING)$/.test(o[1]) && o[3] === 131); return n.length ? n[n.length - 1][1] : null; };
  const g = gauge();
  let v = [0, 700];
  g.serve = (now) => snapshot(now, { 'com.jci.vbs.bcm.CarSpeedResp': 10000 + 100 * v[0], 'com.jci.vbs.vdt.EngAout_N_Actl': v[1] / 2 });
  for (const [speed, rpm, want] of [[0, 700, 'STOP'], [20, 1200, 'SLOW'], [31, 1500, 'NORMAL'], [27, 1500, 'NORMAL'], [24, 1300, 'SLOW'],
    [50, 2600, 'RACING'], [50, 2300, 'RACING'], [50, 2100, 'NORMAL']]) {
    v = [speed, rpm]; g.run(3);
    assert.equal(lit(g), want, speed + ' km/h, ' + rpm + ' rpm');
  }
  g.key(13); g.key(39); for (let i = 0; i < 4; i++) g.key(77);    // settings, second page, fifth row
  g.key(13); g.key(38); g.ops.length = 0;
  v = [0, 700]; g.run(3);
  assert.equal(lit(g), null, 'switched off');
});

test('torque dial: in place of coolant in both designs, to 10 Nm; 0 idling at a standstill', () => {
  for (const [design, x] of [['fc', 210], ['fd', 206 - Math.sqrt(3) * 72]]) {
    const at = (g) => { const n = g.ops.filter((o) => o[0] === 'fillText' && Math.abs(o[2] - x) < 1 && (Math.abs(o[3] - 176) < 2 || Math.abs(o[3] - 236) < 2)); return n.length ? n[n.length - 1][1] : null; };
    const g = gauge({ search: '?d=' + design });
    let v;
    g.serve = (now) => snapshot(now, { 'com.jci.vbs.bcm.CarSpeedResp': 10000 + 100 * v[2], 'com.jci.vbs.vdt.EngAout_N_Actl': v[1] / 2, 'trial.FuelMlH': v[0] });
    // The numbers are those of devkit/au/tools/power_trial.py: 20 L/h at 2000 rpm is 249 Nm. That fit counted
    // 0.195 mL a pulse; dbus.awk now counts 0.200, so the same pulses read K times the mL: same torque.
    const K = 0.200 / 0.195;
    for (const [ml, rpm, speed, want] of [[20000, 2000, 60, '250'], [1404, 700, 0, '0'], [null, 1500, 60, '—'], [35000, 2100, 60, '350'], [200000, 3000, 90, '420']]) {
      v = [ml === null ? null : Math.round(ml * K), rpm, speed]; g.run(3);
      assert.equal(at(g), want, design + ' ' + ml + ' mL/h, ' + rpm + ' rpm');
    }
    assert.ok(!g.ops.some((o) => o[0] === 'fillText' && /水溫|COOLANT/.test(o[1])));
  }
});

test('monitor panel: intake and coolant, battery too in FD; a dash without a reading', () => {
  const S = 'smdb.vdm_vdt_current_data.';
  for (const [design, full, none] of [['fc', ['31°C', '95°C'], 2], ['fd', ['79%', '31°C', '95°C'], 3]]) {
    // Its values are the only text drawn right-aligned to x 126.
    const at = (g) => { g.ops.length = 0; g.run(2); return g.ops.filter((o) => o[0] === 'fillText' && o[2] === 126).map((o) => o[1]); };
    const g = gauge({ search: '?d=' + design });
    let v = {};
    g.serve = (now) => snapshot(now, v);
    g.run(3); v = { [S + 'DR_IntakeAirTemp']: 71, [S + 'EngClnt_Te_Actl']: 135, [S + 'Battery_StateOfCharge']: 158 };
    assert.deepEqual(at(g).slice(-full.length), full, design);
    v = {};
    assert.deepEqual(at(g).slice(-none), Array(none).fill('—'), design);
  }
});

test('estimated power: only with ?hp=1; from fuel flow and rpm, to 5 hp', () => {
  const at = (g) => { const n = g.ops.filter((o) => o[0] === 'fillText' && o[2] === 420 && Math.abs(o[3] - 314) < 2); return n.length ? n[n.length - 1][1] : null; };
  const g = gauge({ search: '?hp=1' });
  let v;
  g.serve = (now) => snapshot(now, { 'com.jci.vbs.vdt.EngAout_N_Actl': v[1] && v[1] / 2, 'trial.FuelMlH': v[0] });
  // The numbers are fuel_kw() of devkit/au/tools/power_trial.py: 249 Nm at 2000 rpm is 70 hp.
  const K = 0.200 / 0.195;                                       // see the torque dial test
  for (const [ml, rpm, want] of [[20000, 2000, '70'], [1400, 700, '0'], [null, 1500, '—'], [35000, 2100, '105'], [200000, 3000, '175']]) {
    v = [ml === null ? null : Math.round(ml * K), rpm]; g.run(3);
    assert.equal(at(g), want, ml + ' mL/h, ' + rpm + ' rpm');
  }
  const plain = gauge(); v = [20000, 2000]; plain.serve = g.serve; plain.run(3);
  assert.equal(at(plain), null);
});

test('heading arc: shown from trial.HeadingDeg on the car, hidden without it (2026-12-24)', () => {
  for (const search of ['', '?d=fd']) {
    const deg = (g) => g.ops.filter((o) => o[0] === 'fillText' && /^\d{3}°$/.test(o[1])).map((o) => o[1]);
    const g = gauge({ search }); let v = { 'trial.HeadingDeg': 205 };
    g.serve = (now) => snapshot(now, v);
    g.run(3);
    assert.ok(deg(g).includes('205°'), search + ': heading digits drawn, got ' + deg(g));
    assert.ok(g.ops.some((o) => o[0] === 'fillText' && o[1] === 'SW'), search + ': the compass point under the mark is labelled');
    v = {}; g.ops.length = 0; g.run(3);
    assert.deepEqual(deg(g), [], search + ': no heading, no digits');
    v = { 'trial.HeadingDeg': 400 }; g.ops.length = 0; g.run(3);
    assert.deepEqual(deg(g), [], search + ': out-of-range heading is ignored');
  }
});

// What the settings page shows: the row in focus is the large name under the still (x 396, y 356).
function focus(g) { const n = g.ops.filter((o) => o[0] === 'fillText' && o[2] === 396 && o[3] === 356); return n.length ? n[n.length - 1][1] : null; }
function kept(g) { return JSON.parse(g.store['cphud-gauges']); }
const [PRESS, CW, CCW, LEFT, UP, RIGHT, DOWN] = [13, 77, 78, 37, 38, 39, 40];
function opened(opts) { const g = gauge(opts); g.serve = (now) => snapshot(now); g.run(3); g.key(PRESS); return g; }

test('settings: the knob goes through every row of all pages and stops at both ends; the stick turns pages', () => {
  const g = opened(), seen = [focus(g)];
  g.key(CCW); assert.equal(focus(g), 'RXFC', 'stops at the top');
  for (let i = 0; i < 20; i++) { g.key(CW); if (focus(g) !== seen[seen.length - 1]) seen.push(focus(g)); }
  // [2026-12-24] The heading row is back on the car: the trial now reads the heading (GetPosition).
  assert.deepEqual(seen, ['RXFC', 'RXFD', '狀態顯示', '速度條', '速度上限', '數位車速', '行駛狀態', '檔位面板', '方位弧',
    'G 值軌跡', '峰值標記', '換檔動畫', '發光效果', '恢復預設']);
  g.key(RIGHT); assert.equal(focus(g), '恢復預設', 'no page after the last');
  g.key(LEFT); assert.equal(focus(g), '狀態顯示');
  g.key(DOWN); assert.equal(focus(g), '狀態顯示');
  g.key(LEFT); assert.equal(focus(g), 'RXFC');
  g.key(LEFT); assert.equal(focus(g), 'RXFC');
  assert.equal(g.store['cphud-gauges'], undefined, 'looking changes nothing');
});

test('settings: a gauge is used only when pressed; each keeps its own settings; reset asks first', () => {
  const g = opened();
  g.key(CW); g.run(1); g.key(UP); g.key(PRESS);       // looked at RXFD, left, came back
  assert.equal(focus(g), 'RXFC', 'back on the gauge in use');
  g.key(RIGHT); g.key(PRESS);                         // RXFC: status off
  g.key(CW); g.key(CW); g.key(PRESS);                 // speed top 260 -> 330
  g.key(LEFT); g.key(CW); g.key(PRESS);               // use RXFD
  assert.equal(kept(g).gauge, 'rxfd');
  assert.deepEqual([kept(g).sets.rxfc.status, kept(g).sets.rxfc.vmax], [false, 2]);
  assert.deepEqual([kept(g).sets.rxfd.status, kept(g).sets.rxfd.vmax], [true, 1]);
  g.key(RIGHT); g.key(PRESS);                         // RXFD: status off too
  for (let i = 0; i < 20; i++) g.key(CW);
  g.key(PRESS); assert.equal(kept(g).sets.rxfd.status, false, 'asked, not done');
  g.key(CCW); g.key(CW); g.key(PRESS); assert.equal(kept(g).sets.rxfd.status, false, 'moving away takes it back');
  g.key(PRESS); assert.equal(kept(g).sets.rxfd.status, true);
  assert.equal(kept(g).sets.rxfc.status, false, 'the other gauge is left alone');
  assert.equal(kept(g).gauge, 'rxfd');
});

test('settings: kept over a restart; the old shared settings are taken over; a damaged store gives defaults', () => {
  const old = JSON.stringify({ design: 'fd', vmax: 0, pace: false, glow: 'x' });
  const g = opened({ store: { 'cphud-analog-settings': old } });
  assert.equal(focus(g), 'RXFD');
  g.key(PRESS);
  for (const id of ['rxfc', 'rxfd']) assert.deepEqual([kept(g).sets[id].vmax, kept(g).sets[id].pace, kept(g).sets[id].glow], [0, false, true]);
  assert.equal(g.store['cphud-analog-settings'], old, 'left for an older package');
  assert.equal(focus(opened({ store: g.store })), 'RXFD');
  for (const bad of ['{', '7', 'null', '{"gauge":"gone","sets":{"rxfc":{"vmax":9}}}']) assert.equal(focus(opened({ store: { 'cphud-gauges': bad } })), 'RXFC');
});

test('settings: tells the overlay when it opens and closes; Back returns to the gauge', () => {
  const g = opened();
  assert.ok(g.messages.includes('cphud:page:settings'));
  g.key(8);
  assert.equal(g.messages[g.messages.length - 1], 'cphud:page:gauge');
  assert.equal(last(g, 2).length, 2);
});

test('covers: the settings page decodes each design once, however often it goes back and forth', () => {
  const g = opened({ covers: { fc: 'data:fc', fd: 'data:fd' } });
  g.images.filter((i) => /^data:/.test(i.src)).forEach((i) => i.onload());
  for (let i = 0; i < 6; i++) { g.key(i % 2 ? CCW : CW); g.run(1); g.images.filter((x) => /^data:/.test(x.src) && !x.done).forEach((x) => { x.done = true; x.onload(); }); }
  assert.equal(g.images.filter((i) => /^data:/.test(i.src)).length, 2);
});

test('settings open and close over live data, in both designs and in miles', () => {
  const g = gauge({ cphud: { units: 'mph' } });
  g.serve = (now) => snapshot(now, { 'com.jci.vbs.bcm.CarSpeedResp': 20000 });
  g.run(3);
  g.key(13); g.run(1); g.key(77); g.run(1); g.key(13); g.run(1);  // open, next gauge, use it
  g.key(38);
  assert.equal(last(g, 2).length, 2);
});
