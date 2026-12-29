// SPDX-License-Identifier: AGPL-3.0-or-later
// package.js with the owner's covers (COVERS=1): cut PNG covers go in; JPEG ones are refused (run 074:
// cutting a JPEG on the car took 1814 ms and the gauge closed as soon as it opened).
'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { spawnSync } = require('node:child_process');

function pack(coversText) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'gauge-pack-'));
  const covers = path.join(dir, 'covers.js');
  fs.writeFileSync(covers, coversText);
  const r = spawnSync(process.execPath, [path.join(__dirname, 'package.js'), path.join(dir, 'out')],
    { env: Object.assign({}, process.env, { COVERS: '1', CPHUD_COVERS_LOCAL: covers }), encoding: 'utf8' });
  const page = path.join(dir, 'out', 'cphud-gauge-trial', 'index.html');
  const html = fs.existsSync(page) ? fs.readFileSync(page, 'utf8') : null;
  fs.rmSync(dir, { recursive: true, force: true });
  return { status: r.status, err: r.stderr, html };
}

test('cut PNG covers go into the page', () => {
  const r = pack('window.gaugeCovers={"fc":"data:image/png;base64,QUJD"};');
  assert.equal(r.status, 0, r.err);
  assert.match(r.html, /data:image\/png;base64,QUJD/);
});

test('JPEG covers are refused, with what to run', () => {
  const r = pack('window.gaugeCovers={"fc":"data:image/jpeg;base64,QUJD"};');
  assert.notEqual(r.status, 0);
  assert.match(r.err, /precut_covers\.py/);
  assert.equal(r.html, null, 'nothing written');
});
