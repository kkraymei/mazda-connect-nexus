// SPDX-License-Identifier: AGPL-3.0-or-later
'use strict';
const fs = require('node:fs');
const path = require('node:path');
const crypto = require('node:crypto');
const au = path.resolve(__dirname, '../..');
const out = path.resolve(process.argv[2] || path.join(au, '../dist/cphud-gauge-trial'));
const files = new Map();
function source(relative) { return fs.readFileSync(path.resolve(au, relative), 'utf8').replace(/\r\n/g, '\n'); }
// [2026-12-14] The trial shows the ring gauge (au/ui/design/analog.html, RXFC / RXFD) instead of the old
// three-page gauge (au/ui/page, on hold). The page goes in as it is, with one script line in front of
// its own that switches it to the car's /live.json (CPHUD.parkTrial).
function ringGauge() {
  // The cover pictures are other people's artwork, kept on this computer only (git ignores them).
  // Only COVERS=1 puts them in, for the owner's own car: a package that is published must not have them.
  const local = process.env.CPHUD_COVERS_LOCAL || 'ui/design/covers.local.js';   // the variable: tests only
  const covers = process.env.COVERS === '1';
  if (covers && !fs.existsSync(path.resolve(au, local))) throw new Error('COVERS=1, but there is no ' + local);
  if (covers) console.log('with the local cover pictures: do not publish');
  // [2026-12-23] Run 074: a JPEG cover took the car's Opera 1814 ms to cut, the heartbeat went stale and the
  // gauge closed as soon as it opened. The covers are cut on the computer instead; a JPEG one is refused here.
  if (covers && /data:image\/jpeg/.test(source(local)))
    throw new Error(local + ' still holds JPEG covers: run python3 product/au/ui/trial/precut_covers.py first ' +
      '(needs Pillow), or devkit/au/tools/gauge_patch.py, which does it for you');
  const html = source('ui/design/analog.html').replace('<script src="covers.local.js"></script>',
    () => covers ? '<script>' + source(local) + '</script>' : '');
  const marker = '<canvas id="c" width="800" height="480"></canvas>\n<script>';
  if (html.split(marker).length !== 2) throw new Error('analog.html: canvas / script marker not found');
  return html.replace(marker, () => '<canvas id="c" width="800" height="480"></canvas>\n' +
    '<script>var CPHUD = { parkTrial: true };</script>\n<script>');
}
files.set('t', source('usb/t').replace(/cphud-au-lock/g, 'cphud-gauge-usb-lock'));
files.set('tweaks.sh', source('ui/trial/tweaks.sh'));
files.set('jci-autoupdate', '\n');
const prefix = 'cphud-gauge-trial/';
for (const file of ['start.sh', 'overlay.js', 'dbus.awk']) files.set(prefix + file, source('ui/trial/' + file));
files.set(prefix + 'normalize.awk', source('ui/trial/normalize.awk'));
files.set(prefix + 'index.html', ringGauge());
files.set(prefix + 'TRIAL', 'parking trial 2 (ring gauge)\n');
const lines = [];
for (const [relative, content] of files) {
  const dest = path.join(out, relative);
  fs.mkdirSync(path.dirname(dest), { recursive: true });
  fs.writeFileSync(dest, content);
  lines.push(crypto.createHash('md5').update(content).digest('hex') + '  ./' + relative);
}
fs.writeFileSync(out + '.md5', lines.join('\n') + '\n');
console.log(out);
