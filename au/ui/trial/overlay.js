/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Appended to the stock ecoenergy script in the temporary bind mount. */
(function () {
  'use strict';
  var origin = 'http://127.0.0.1:2951';
  function trace(stage) {
    if (!window.Image) return;
    var pixel = new window.Image();
    pixel.src = origin + '/trial-' + stage + '.gif';
  }
  // [2026-12-15] Runs 046-047: the fuel monitor was opened while the trial ran and showed the stock
  // screen, and no request at all reached the trial (not even overlay-loaded). 'run' says this code
  // was executed at all (once per entry file that loads); 'skip-*' says which check stopped it.
  trace('run');
  var fw = typeof framework === 'undefined' ? null : framework;
  var common = fw && fw.common;
  if (!common) { trace('skip-no-common'); return; }
  if (common.cphudTrial) return;                  // already started from another entry file
  if (typeof common.handleControllerEvent !== 'function') { trace('skip-no-handler'); return; }
  common.cphudTrial = true;
  var stock = common.handleControllerEvent;
  var stockAlert = common.handleAlert;
  var frame = null, attempted = false, deadline = 0, heartbeat = 0, inSettings = false;
  var keys = { cw: 77, ccw: 78, left: 37, right: 39, up: 38, down: 40, select: 13 };
  function close() {
    if (frame && frame.parentNode) frame.parentNode.removeChild(frame);
    frame = null; inSettings = false;
  }
  window.addEventListener('message', function (event) {
    if (!frame || event.origin !== origin || event.source !== frame.contentWindow) return;
    if (event.data === 'cphud:live') {
      if (!heartbeat) trace('live');
      heartbeat = new Date().getTime();
      frame.style.visibility = 'visible';
    } else if (event.data === 'cphud:page:settings') inSettings = true;
    else if (event.data === 'cphud:page:gauge') inSettings = false;
    else if (event.data === 'cphud:exit') close();
  }, false);
  common.handleControllerEvent = function (name) {
    if (!frame) return stock.apply(this, arguments);
    if (name === 'goBack') {
      // [2026-12-23] With its settings open, Back returns to the gauge. Once only: should the page not
      // answer, the next Back closes it as before.
      if (inSettings && frame.style.visibility === 'visible') {
        inSettings = false;
        frame.contentWindow.postMessage('cphud:key:8', origin);
        return;
      }
      close();
      return stock.apply(this, arguments);
    }
    if (frame.style.visibility === 'visible' && Object.prototype.hasOwnProperty.call(keys, name)) {
      frame.contentWindow.postMessage('cphud:key:' + keys[name], origin);
      return;
    }
    // [2026-11-15] The stock controller sends leftStart/rightStart/selectStart/... before each
    // left/right/select. Passed through, the stock fuel monitor switched its own screen under the
    // page (input briefly disabled), so a nudge at times seemed stuck. While the page is shown it
    // owns these keys: swallow every other phase of them; only goBack and unrelated keys pass.
    if (frame.style.visibility === 'visible' && /^(left|right|up|down|select|cw|ccw)[A-Z]/.test(String(name))) return;
    return stock.apply(this, arguments);
  };
  if (typeof stockAlert === 'function') {
    common.handleAlert = function () {
      close();
      return stockAlert.apply(this, arguments);
    };
  }
  trace('overlay-loaded');
  window.setInterval(function () {
    var eco = framework.getCurrentApp() === 'ecoenergy';
    // [2026-11-17] No at-speed check: the gauge stays up while driving (user decision). It still
    // closes on stale data (no heartbeat), leaving the fuel monitor, a stock alert, or Back.
    var allowed = eco && !common._wink && framework.getInputEnabled();
    var now = new Date().getTime();
    if (frame && (!allowed || now > deadline || (heartbeat && now - heartbeat > 2500))) close();
    if (!eco) attempted = false;
    if (allowed && !attempted) {
      attempted = true;
      trace('opening');
      frame = document.createElement('iframe');
      frame.title = 'CMU gauge trial';
      frame.style.cssText = 'position:fixed;left:0;top:0;width:800px;height:480px;border:0;z-index:10000;visibility:hidden';
      frame.src = origin + '/?warm=off';
      heartbeat = 0;
      deadline = now + 12000;
      document.body.appendChild(frame);
    }
    if (frame && heartbeat) deadline = heartbeat + 2500;
  }, 250);
}());
