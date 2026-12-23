// SPDX-License-Identifier: AGPL-3.0-or-later
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const code = fs.readFileSync(path.join(__dirname, 'overlay.js'), 'utf8');

function fixture() {
  const state = { app: 'system', frames: [], events: [], atSpeed: false, inputEnabled: true, now: 1000 };
  const body = {
    appendChild(frame) { frame.parentNode = body; state.frames.push(frame); },
    removeChild(frame) { state.frames.splice(state.frames.indexOf(frame), 1); },
  };
  const common = {
    getAtSpeedValue: () => state.atSpeed,
    handleControllerEvent: (key) => state.events.push(key),
    handleAlert: () => state.events.push('stock alert'),
  };
  const window = {
    addEventListener: (_, handler) => { state.message = handler; },
    setInterval: (tick) => { state.tick = tick; },
  };
  const document = {
    body,
    createElement: () => ({ style: { visibility: 'hidden' }, contentWindow: { postMessage: (m) => state.events.push(m) } }),
  };
  vm.runInNewContext(code, {
    framework: { common, getCurrentApp: () => state.app, getInputEnabled: () => state.inputEnabled },
    window, document, Date: function () { this.getTime = () => state.now; },
  });
  function send(data, origin = 'http://127.0.0.1:2951') {
    state.message({ data, origin, source: state.frames[0].contentWindow });
  }
  function enter() { state.app = 'ecoenergy'; state.tick(); }
  return { state, common, send, enter };
}

test('opens once OEM input becomes available after the context changes', () => {
  const { state, enter } = fixture();
  state.inputEnabled = false;
  enter();
  assert.equal(state.frames.length, 0);
  state.inputEnabled = true;
  state.tick();
  assert.equal(state.frames.length, 1);
});

test('Back leaves the settings page first, then the gauge; a page that does not answer still closes', () => {
  const { state, common, send, enter } = fixture();
  enter(); send('cphud:live');
  send('cphud:page:settings', 'http://example.invalid');
  send('cphud:page:settings');
  common.handleControllerEvent('goBack');
  assert.deepEqual(state.events, ['cphud:key:8']);
  assert.equal(state.frames.length, 1);
  common.handleControllerEvent('goBack');           // no 'cphud:page:gauge' came: closed all the same
  assert.deepEqual(state.events, ['cphud:key:8', 'goBack']);
  assert.equal(state.frames.length, 0);
  const b = fixture();
  b.enter(); b.send('cphud:live'); b.send('cphud:page:settings'); b.send('cphud:page:gauge');
  b.common.handleControllerEvent('goBack');
  assert.deepEqual(b.state.events, ['goBack']);
  assert.equal(b.state.frames.length, 0);
});

test('live heartbeat enables rotary control; Back passes through and does not reopen', () => {
  const { state, common, send, enter } = fixture();
  enter();
  send('cphud:live', 'http://example.invalid');
  assert.equal(state.frames[0].style.visibility, 'hidden');
  send('cphud:live');
  assert.equal(state.frames[0].style.visibility, 'visible');
  common.handleControllerEvent('cw');
  common.handleControllerEvent('goBack');
  state.tick();
  assert.deepEqual(state.events, ['cphud:key:77', 'goBack']);
  assert.equal(state.frames.length, 0);
});

test('stays open while driving (stock at-speed state does not close it)', () => {
  const f = fixture();
  f.enter();
  f.send('cphud:live');
  f.state.atSpeed = true;
  f.state.now += 1000;
  f.send('cphud:live');
  f.state.tick();
  assert.equal(f.state.frames.length, 1);
  assert.equal(f.state.frames[0].style.visibility, 'visible');
});

test('stale data, context switch, stock alert and page exit close the page', () => {
  for (const close of [
    (f) => { f.state.now += 3100; f.state.tick(); },
    (f) => { f.state.app = 'carplay'; f.state.tick(); },
    (f) => { f.common.handleAlert(); assert.deepEqual(f.state.events, ['stock alert']); },
    (f) => f.send('cphud:exit'),
  ]) {
    const f = fixture();
    f.enter();
    f.send('cphud:live');
    close(f);
    assert.equal(f.state.frames.length, 0);
  }
});

test('while shown, the Start phase of a nudge never reaches the stock app', () => {
  const { state, common, send, enter } = fixture();
  enter();
  send('cphud:live');
  for (const k of ['leftStart', 'left', 'rightStart', 'right', 'selectStart', 'select', 'goBack']) common.handleControllerEvent(k);
  assert.deepEqual(state.events, ['cphud:key:37', 'cphud:key:39', 'cphud:key:13', 'goBack']);
});

test('before the page is shown, every key still goes to the stock app', () => {
  const { state, common, enter } = fixture();
  enter();
  common.handleControllerEvent('leftStart');
  common.handleControllerEvent('left');
  assert.deepEqual(state.events, ['leftStart', 'left']);
});

// [2026-12-15] Pixels that tell, on the car, whether the appended code ran and why it stopped.
function pixels(context) {
  const seen = [];
  context.window = Object.assign({ addEventListener() {}, setInterval() {} }, context.window || {}, {
    Image: function () { const p = {}; Object.defineProperty(p, 'src', { set: (v) => seen.push(v.replace('http://127.0.0.1:2951/', '')) }); return p; },
  });
  context.document = context.document || { body: {}, createElement: () => ({ style: {} }) };
  context.Date = Date;
  vm.runInNewContext(code, context);
  return seen;
}
test('traces that it ran, then overlay-loaded', () => {
  const common = { handleControllerEvent() {}, handleAlert() {} };
  assert.deepEqual(pixels({ framework: { common, getCurrentApp: () => 'system', getInputEnabled: () => true } }),
    ['trial-run.gif', 'trial-overlay-loaded.gif']);
});
test('says why it stopped: no framework.common, no controller handler; silent when already started', () => {
  assert.deepEqual(pixels({ framework: {} }), ['trial-run.gif', 'trial-skip-no-common.gif']);
  assert.deepEqual(pixels({}), ['trial-run.gif', 'trial-skip-no-common.gif']);
  assert.deepEqual(pixels({ framework: { common: {} } }), ['trial-run.gif', 'trial-skip-no-handler.gif']);
  assert.deepEqual(pixels({ framework: { common: { cphudTrial: true, handleControllerEvent() {} } } }), ['trial-run.gif']);
});
