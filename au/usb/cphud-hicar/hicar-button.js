/* SPDX-License-Identifier: AGPL-3.0-or-later
 * cphud resident HiCar (14.7): the HiCar button in the home screen's status bar, where the stock GUI
 * puts its CarPlay / Android Auto button (apps/system/js/systemApp.js _setRemoteUIButton). guimount.sh
 * appends this file to the stock systemApp.js before Opera loads it. Opera 12: ES5 only.
 *
 * Every 2 s it asks the HiCar probe (http://127.0.0.1:2952, an image, so no cross-origin rules apply)
 * whether a HiCar picture exists: /state.gif loads (200) while one does, fails otherwise (404, or no
 * probe at all). While it does, and no stock CarPlay / Android Auto button is there, the button shows
 * (common.setRemoteUiButton, the same call the stock app makes); selecting it with the knob loads
 * /show.gif, which brings HiCar back. The stock button always wins: a real CarPlay / AA phone keeps its
 * own button. Nothing here goes to MMUI. Any error leaves the stock GUI as it was.
 *
 * 14.13: the volume bar. HiCar's player shows the GUI for 1.25 s when the volume changes, so the stock
 * volume bar can be seen; until now that was the whole home screen over HiCar's picture. Now, when MMUI
 * sends the volume to the GUI (audiosettings AmplifierVolumeSetting) and the probe says HiCar's picture
 * is on screen (/view.gif), everything but the bar (SbnCtrl, the status bar notification) turns
 * transparent for 2.5 s, as in the stock Android Auto context (FullTransparent.png): the bar shows over
 * HiCar's picture, as over CarPlay and AA. The player waits 0.2 s before it shows the GUI, for this. */
(function () {
    if (window.cphudHicarButton) return;
    var self = window.cphudHicarButton = { origin: 'http://127.0.0.1:2952', every: 2000, n: 0, polls: 0, shows: 0, last: null, label: 'HiCar' };
    var ICON = 'apps/system/images/Android_Auto_Active.png';

    function ping(path, cb) {   /* cb(true) when the image loads, cb(false) on error or after 1.5 s */
        var img = new window.Image(), done = false;
        var t = window.setTimeout(function () { finish(false); }, 1500);
        function finish(ok) { if (done) return; done = true; window.clearTimeout(t); img.onload = img.onerror = null; cb(ok); }
        img.onload = function () { finish(true); };
        img.onerror = function () { finish(false); };
        img.src = self.origin + path + '?n=' + (self.n++);
    }

    function system() {
        var fw = window.framework;
        if (!fw || !fw.common || !fw.common._cachedTemplate || !fw.common._remoteUiBtns || typeof fw.getAppInstance != 'function') return null;
        return fw.getAppInstance('system') || null;
    }

    function config(app) {
        return {
            ctxtList: ['HomeScreen'],
            iconPath: ICON,
            appData: 'SelectHiCar',
            appName: 'androidauto',   /* the AA button's look (focus and pressed classes) */
            cphudHicar: true,
            selectCallback: function () {
                self.shows++;
                ping('/show.gif', function () {});
            },
            onFocusCallback: function () {   /* the main menu's caption, as for CarPlay / AA */
                try {
                    var t = app._currentContextTemplate;
                    if (app._currentContext && app._currentContext.ctxtId === 'HomeScreen' && t && t.mainMenuControl) t.mainMenuControl.setText(self.label);
                } catch (e) {}
            }
        };
    }

    function set(app, on) {
        window.framework.common.setRemoteUiButton('system', on, on ? config(app) : null);
        try { app._sendRemoteUiButtonStatus(on); } catch (e) {}
        self.last = on;
    }

    /* 14.12: the reverse camera. User, after car run 030: HiCar covered the camera picture while reversing.
     * MMUI moves the GUI to the backupparking app for the camera (BackupCameraDisplay and its other
     * contexts); every MMUI message goes through framework.routeMmuiMsg, so it is wrapped here and the
     * probe hears /camera-on.gif at once, before the GUI has even drawn the context. /camera-off.gif
     * goes 1 s after a context of another app, if the GUI is not back in backupparking by then. The
     * 2 s tick says it again while the camera is on (a probe that started while reversing). */
    self.camera = false; self.cameraOff = null; self.cameraOns = 0;
    function cameraOn() {
        if (self.cameraOff) { window.clearTimeout(self.cameraOff); self.cameraOff = null; }
        if (!self.camera) self.cameraOns++;
        self.camera = true;
        ping('/camera-on.gif', function () {});
    }
    function currentApp() {
        try { return window.framework.getCurrentApp(); } catch (e) { return null; }
    }
    function cameraMaybeOff() {
        if (!self.camera || self.cameraOff) return;
        self.cameraOff = window.setTimeout(function () {
            self.cameraOff = null;
            if (currentApp() === 'backupparking') return;
            self.camera = false;
            ping('/camera-off.gif', function () {});
        }, 1000);
    }
    /* 14.15: user, after car run 038: the bar itself looked see-through over HiCar (its image is only a
     * frame, transparent inside: the stock GUI draws it over its own dark page; CarPlay shows it filled),
     * and the home screen's buttons sometimes showed through while turning the knob: the style came only
     * after the /view.gif answer, the player shows the GUI 0.2 s after the change. Now the style stays on
     * the whole time HiCar's picture is on screen (the GUI cannot be seen then anyway): the 2 s tick puts
     * it on, a check every 0.5 s while it is on takes it off once the picture goes (hidden, camera, ended,
     * no probe), a context change at once. The bar gets a black inside, as over CarPlay. */
    self.clear = false; self.clearCheck = null; self.clears = 0; self.volumes = 0; self.viewEvery = 500;
    var CLEAR_ID = 'cphudHicarClear';
    var CLEAR_CSS = 'html,body{background:transparent!important;background-image:none!important}' +
                    'body>*:not(.SbnCtrl){visibility:hidden!important}' +
                    '.SbnCtrl{background-color:#000!important}';
    function clearOff() {
        if (self.clearCheck) { window.clearTimeout(self.clearCheck); self.clearCheck = null; }
        var el = document.getElementById(CLEAR_ID);
        if (el && el.parentNode) el.parentNode.removeChild(el);
        self.clear = false;
    }
    function check() {   /* while clear: is HiCar's picture still on screen? */
        self.clearCheck = window.setTimeout(function () {
            self.clearCheck = null;
            if (!self.clear) return;
            ping('/view.gif', function (on) { if (!self.clear) return; if (on) check(); else clearOff(); });
        }, self.viewEvery);
    }
    function clearOn() {
        if (!document.getElementById(CLEAR_ID)) {
            var el = document.createElement('style');
            el.id = CLEAR_ID; el.type = 'text/css';
            el.appendChild(document.createTextNode(CLEAR_CSS));
            (document.getElementsByTagName('head')[0] || document.documentElement).appendChild(el);
        }
        if (!self.clear) { self.clears++; self.clear = true; check(); }
    }
    function viewCheck() { ping('/view.gif', function (on) { if (on) clearOn(); }); }   /* only over HiCar's own picture */
    function volume() {
        self.volumes++;
        if (!self.clear) viewCheck();
    }
    self.watch = function (msg) {
        if (!msg) return;
        if (msg.msgType === 'msg' && msg.uiaId === 'audiosettings' && msg.msgId === 'AmplifierVolumeSetting') { volume(); return; }
        if (msg.msgType !== 'ctxtChg') return;
        if (self.clear) clearOff();   /* the GUI goes somewhere: show it whole */
        if (msg.uiaId === 'backupparking') cameraOn();
        else cameraMaybeOff();
    };
    function hook() {
        var fw = window.framework;
        if (!fw || typeof fw.routeMmuiMsg != 'function' || fw.routeMmuiMsg.cphudHicar) return;
        var stock = fw.routeMmuiMsg;
        var ours = function (msg) {
            try { self.watch(msg); } catch (e) {}
            return stock.apply(this, arguments);
        };
        ours.cphudHicar = true;
        fw.routeMmuiMsg = ours;
    }
    hook();

    self.tick = function () {
        try {
            hook();
            if (currentApp() === 'backupparking') cameraOn();
            else cameraMaybeOff();
        } catch (e) {}
        try {
            if (!system()) return;
            self.polls++;
            ping('/state.gif', function (hicar) {
                try {
                    var app = system(); if (!app) return;
                    var cur = window.framework.common._remoteUiBtns.system;
                    if (cur && !cur.cphudHicar) return;   /* a stock CarPlay / AA button: leave it */
                    var ours = !!cur;
                    if (hicar && !self.clear) viewCheck();   /* 14.15: the clear style while HiCar's picture is on screen */
                    if (hicar && !ours) {   /* 14.14: the same port is CarLife's when CarLife runs (/carlife.gif) */
                        set(app, true);
                        ping('/carlife.gif', function (c) { self.label = c ? 'CarLife' : 'HiCar'; });
                    }
                    else if (!hicar && ours) set(app, false);
                } catch (e) {}
            });
        } catch (e) {}
    };
    window.setInterval(self.tick, self.every);
})();
