# SPDX-License-Identifier: AGPL-3.0-or-later
"""Fake audio manager (com.xsembedded.service.AudioManagement) for view.test.sh: the methods
hicar-view --audio calls, with the unit's signatures (libjciamclient's introspection). Every call
is written to the log file as one line; requestAudioFocus is answered and then a Notify signal is
sent, as the unit's manager does on a focus change.

    python3 fake_am.py <bus address> <log file> [deny | request]

(12.3) "request": the typed openSession is refused (as on the car in run 025) and the generic
Request(methodName, JSON arguments) -> JSON result does the work, as the unit's own client library
uses it; its calls are logged as "Request <method> <arguments>".
(12.4) The argument types are checked as the unit's /usr/bin/audioMgr.lua does (car run 027:
ERR_ARG_TYPE for focusType / requestType given as numbers and playing given as a number), and
after a granted request the client is called back at the busName / objectPath of openSession
(Request("onAudioFocusChange", JSON)); its answer is logged as "callback <reply>".
(view 7) A unique bus name (":1.177") in the JSON openSession is refused with ERR_BUS_NAME, as the
unit's manager did in car run 030.
"""
import json
import sys

import dbus
import dbus.service
from dbus.mainloop.glib import DBusGMainLoop
from gi.repository import GLib

IF = "com.xsembedded.ServiceProvider"


class Am(dbus.service.Object):
    def __init__(self, bus, log, mode):
        super().__init__(bus, "/com/xse/service/AudioManagement/AudioApplication")
        self.log, self.deny, self.request_only, self.next = log, mode == "deny", mode == "request", 7
        self.clients = {}

    def note(self, s):
        with open(self.log, "a") as f:
            f.write(s + "\n")

    def ok(self):
        return dbus.Struct((dbus.Int32(0), "OK", ""), signature="iss")

    @dbus.service.method(IF, in_signature="sss", out_signature="i(iss)")
    def openSession(self, bus_name, path, dest):
        self.note("openSession %s %s %s" % (bus_name, path, dest))
        if self.request_only:
            raise dbus.exceptions.DBusException("openSession", name="com.jci.Error.Refused")
        sid = self.next
        self.next += 1
        return dbus.Int32(sid), self.ok()

    @dbus.service.method(IF, in_signature="isssi", out_signature="(iss)")
    def registerAudioStream(self, sid, name, mode, typ, focus):
        self.note("registerAudioStream %d %s %s %s %d" % (sid, name, mode, typ, focus))
        return self.ok()

    @dbus.service.method(IF, in_signature="ii", out_signature="(iss)")
    def requestAudioFocus(self, sid, req):
        self.note("requestAudioFocus %d %d" % (sid, req))
        if self.deny:
            return dbus.Struct((dbus.Int32(3), "Denied", "MLENT not allowed"), signature="iss")
        GLib.timeout_add(100, lambda: (self.Notify("audioFocusChangeEvent", '{"sessionId":%d,"newFocus":"gained"}' % sid), False)[1])
        return self.ok()

    @dbus.service.method(IF, in_signature="ii", out_signature="(iss)")
    def audioActive(self, sid, playing):
        self.note("audioActive %d %d" % (sid, playing))
        return self.ok()

    @dbus.service.method(IF, in_signature="is", out_signature="(iss)")
    def abandonAudioFocus(self, sid, reason):
        self.note("abandonAudioFocus %d %s" % (sid, reason))
        return self.ok()

    @dbus.service.method(IF, in_signature="i", out_signature="(iss)")
    def closeSession(self, sid):
        self.note("closeSession %d" % sid)
        return self.ok()

    TYPES = {"sessionId": int, "focusType": str, "requestType": str, "playing": bool, "streamName": str,
             "streamModeName": str, "streamType": str, "reason": str, "busName": str, "objectPath": str, "destination": str}

    @dbus.service.method(IF, in_signature="ss", out_signature="s")
    def Request(self, method, arguments):
        self.note("Request %s %s" % (method, arguments))
        a = json.loads(arguments)
        for k, v in a.items():
            want = self.TYPES.get(k)
            if want is not None and (type(v) is not want):
                names = {int: "number", str: "string", bool: "boolean"}
                raise dbus.exceptions.DBusException(json.dumps({"errCode": 3, "errMsg": "Incorrect arg type for: %s, got %s expected %s"
                                                                % (k, names.get(type(v), "?"), names[want]), "errName": "ERR_ARG_TYPE"}),
                                                    name="com.xsembedded.ServiceProvider.Error")
        if method == "openSession":
            if a.get("busName", "").startswith(":"):   # car run 030: a unique name is refused
                raise dbus.exceptions.DBusException(json.dumps({"errCode": 20, "errMsg": "Malformed bus name: " + a["busName"],
                                                                "errName": "ERR_BUS_NAME"}),
                                                    name="com.xsembedded.ServiceProvider.Error")
            sid = self.next
            self.next += 1
            self.clients[sid] = (a["busName"], a["objectPath"])
            return json.dumps({"sessionId": sid})
        if method == "requestAudioFocus":
            GLib.timeout_add(100, lambda: (self.Notify("audioFocusChangeEvent", '{"sessionId":%d,"newFocus":"gained"}' % a["sessionId"]), False)[1])
            GLib.timeout_add(150, lambda: (self.call_back(a["sessionId"]), False)[1])
        return "{}"

    def call_back(self, sid):
        bus_name, path = self.clients[sid]
        obj = self.connection.get_object(bus_name, path, introspect=False)
        obj.Request("onAudioFocusChange", '{"sessionId":%d,"newFocus":"gained"}' % sid, dbus_interface=IF,
                    reply_handler=lambda r: self.note("callback %s" % r), error_handler=lambda e: self.note("callback error %s" % e))

    @dbus.service.signal(IF, signature="ss")
    def Notify(self, name, payload):
        pass


def main():
    DBusGMainLoop(set_as_default=True)
    bus = dbus.bus.BusConnection(sys.argv[1])
    name = dbus.service.BusName("com.xsembedded.service.AudioManagement", bus)   # kept: dropping it gives the name up
    am = Am(bus, sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else "")
    with open(sys.argv[2], "a") as f:
        f.write("ready\n")
    if sys.argv[3:] == ["volume"]:
        # Send the recorded levels from a connection that does not own the service name.
        signals = Am(dbus.bus.BusConnection(sys.argv[1]), sys.argv[2], "volume")
        for delay, level in ((1200, 336), (1500, 320), (1700, 320), (1900, 304)):
            GLib.timeout_add(delay, lambda value=level:
                             (signals.Notify("VolumeStatus", json.dumps({"params": [1, "VOLUME", value]})), False)[1])
    GLib.MainLoop().run()
    del name, am


if __name__ == "__main__":
    main()
