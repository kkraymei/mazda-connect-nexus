# Unified CarPlay + Android Auto HUD

One package that puts turn-by-turn guidance from **either** phone on the
Mazda CMU150 HUD, with the **speed-limit sign taken from the stock
navigation** (NNG, nav SD card) in both cases. Neither Android Auto nor
CarPlay sends a posted speed limit to the head unit, so the stock nav is
the only source.

## Pieces

| Shim | Loaded into | Role |
| --- | --- | --- |
| `libpatch-blmjcicarplay.so` | `jciCARPLAY` | CarPlay iAP2 maneuvers -> HUD (direct `com.jci.vbs.navi`) |
| `libpatch-blmjciaapa.so` | `jciAAPA` | Android Auto guidance -> svcjcinavi (`GuidanceChangedForHUD`) |
| `libpatch-aap_service.so` | `aap_service` | GAL 1.6 (lanes) for Android Auto, `use_protocol_v1_6` |
| `libpatch-svcjcinavi.so` | `jcinavi` | HUD arbiter: OEM speed into AA frames, OEM speed out to CarPlay, mutes OEM blank frames under CarPlay |

## Speed-limit data path

```
NNG (map + TSR) --GuidanceChangedForHUD--> svcjcinavi --VBS_NAVI_SetHUDDisplayMsgReq--> HUD
                                              |  (merge shim)
          Android Auto --svcnavi signal-------+  AA frame gets the OEM speed spliced in
                                              |
                                              +--> /tmp/hud_oem_speed  "<limit> <unit>"
                                                          |
          CarPlay (jciCARPLAY) --direct VBS frame <-------+  painted with the OEM unit
                 |
                 +--> /tmp/hud_carplay_active (while a CarPlay route runs)
                          -> merge shim drops the OEM blank-maneuver frames (no flicker)
```

When no phone is guiding, the stock nav owns the HUD as usual (speed sign,
native routes). The CarPlay shim only writes the HUD while a CarPlay route is
active. When the route ends, the phone is unplugged, or the stock nav takes
turn-by-turn, it sends one blank-maneuver frame that keeps the OEM limit and
then stops writing.

This replaces the earlier `splim_bridge` / `splim_udpd` shell daemon
(dbus-monitor -> `/data_persist/splim`). The install removes it. If the
svcjcinavi shim is absent, the CarPlay shim still reads `/data_persist/splim`.

## Cluster speed limit from the C3 (`external_speed`)

The instrument cluster shows the limit the C3 (MdPilot) sends it on CAN
`0x35F`: camera sign first, then OSM, then the head-unit map. With
`external_speed = true` in `libpatch.conf` the svcjcinavi shim
(`svcjcinavi/ext_rx.cpp`, protocol in `common/ext_speed.h` and MdPilot
`docs/tsr/hud-sync.md`) listens on UDP 46100 for the same value from the C3,
over a USB cable (below) or the head unit's Wi-Fi network:

- a fresh value (last valid packet at most 1.5 s old) above 0 replaces the
  stock limit on every frame svcjcinavi sends (stock nav and Android Auto),
  and in `/tmp/hud_oem_speed`, so CarPlay paints it too;
- a change is pushed at once: the last frame pair is repeated with the new
  limit over the shim's own `com.jci.vbs.navi` connection (not while CarPlay
  owns the HUD);
- code 0, silence or invalid packets: the stock limit, as without the key;
- each valid packet is answered with the stock limit (`oem`), so the C3 can
  use the head-unit map without reading back its own value from `0x3D1`.

The limit is painted with the unit code the stock nav uses for km/h on the
unit (learned from its frames, 2 until one is seen).

**USB cable link (the intended path, Wi-Fi off).** The C3's spare USB-C
port runs as a USB network card (CDC NCM gadget, MdPilot `c3/usb_link.sh`,
installed by `tools/install_usb_link.sh`), plugged into a head-unit USB port
that the phone does not use. With `external_speed = true` the shim
(`svcjcinavi/link_setup.cpp`, `common/usb_link.h`), once the stock network
start has finished (`/var/run/start_network_ready`):

- loads `cdc_ncm` (shipped but not loaded by the stock firmware; `usbnet` is);
- inserts one firewall rule: UDP 46100 from 192.168.55.0/24 on `usb+`;
- every 2 s, if the interface of the C3 gadget is present, keeps it up as
  192.168.55.1/24 (the C3 is 192.168.55.2). The interface is recognised by
  its USB descriptor (`1d6b:0104`, product "C3 HUD link"), never by name: the
  stock CarPlay gadget is `usb0`. The stock MirrorLink udev rule starts a DHCP
  client on any `cdc_ncm` interface, which clears the address once; the next
  check puts it back.

Packets from 192.168.55.0/24 count only when they arrived on that interface
(`IP_PKTINFO`). Checked so far: C3 gadget to a Linux `cdc_ncm` host (WSL,
kernel 6.18) both ways, and the interface matching on that kernel's sysfs.
**Not yet checked on the car:** the head unit's 3.0.35 `cdc_ncm`, how
usbmgr / CarPlay react to the extra device, the C3 drawing power from the
head-unit port, and the km/h unit code on the HUD.

**Wi-Fi (192.168.53.0/24):** still accepted, but the stock firewall
(`jci-fw.sh`) drops all inbound traffic on `wlan0` and nothing here opens it,
so this path only works if the firewall is changed by hand.

**Why the head unit cannot read `0x35F` itself:** the CMU's CAN module does
receive `0x35F` (`VBS_BUS_CAN_TSR_Control`, internal group `0x14F`), but the
vehicle-interface MCU hands Linux only two decoded fields,
`TSR_Feature_Status` and `TSR_Feature_Mode`; the speed sign is not among them
(`libjcimod_can.so` 74.00.324A, handler at `0x1bf64` reads bytes 7 and 8 of
the group only). So without the C3 (stock GSH7 camera alone) the HUD keeps
the stock-nav limit, as from the factory.

## Street name on EU units

On EU firmware svcjcinavi replaces the street line with a single space before
it reaches the HUD. A capture from a CX-9 EU shows NNG sending the street in
`GuidanceChangedForHUD` while every `SetHUD_Display_Msg2` carried `" "`. Two
keys undo that in the svcjcinavi shim: it re-points the strip at the street
svcjcinavi received (`current_StreetName`):

- `force_street_name`: Android Auto frames (upstream oem-aa-mod key)
- `force_street_name_native`: the stock nav's own route frames. Frames
  without a maneuver keep the blank, so no stale street lingers off-route.

CarPlay does not go through svcjcinavi, so the EU blanking never applies to
it. Its street is whatever iOS sends: the maneuver's road name, else the
maneuver text. Waze has been seen sending neither. The debug package shows
what the phone sends:

```sh
tools/docker-build.sh release blmjcicarplay-debug && tools/package.sh debug
HUD_PKG=dist/hud-mod-debug tools/deploy.sh install
tools/deploy.sh roads        # live: decoded maneuvers + road="..." per pick
```

## Test drives

See [probe.md](probe.md): the diag package plus `tools/deploy.sh probe …`
records D-Bus traffic, raw phone navigation for both projections and the merge
decisions for replay at home.

## Build

```sh
git clone https://github.com/lmagder/m3-toolchain ~/m3-toolchain   # pin: mazda/m3-toolchain.commit
tools/docker-build.sh release                    # x86_64 container, any host
tools/package.sh                                 # -> dist/hud-mod/ + dist/hud-mod.zip
test/unified/run.sh                              # host test of the hand-off (SAN=thread|address, DIAG=1)
test/unified/run_hud_share.sh                    # side-channel edge cases
test/install/run.sh                              # installer scenarios on a CMU config dump
test/probe/run.sh                                # drive recorder
```

## Install

With SSH up on the unit (toolkit USB unlock):

```sh
tools/deploy.sh install     # copy, md5-check, run install.sh, offer reboot
tools/deploy.sh status      # after reboot: which shim is loaded where, live speed
tools/deploy.sh uninstall
```

Or copy `dist/hud-mod/` to the unit and run `sh install.sh` as root.
`install.sh` patches the sm config the unit actually boots (`sm.conf` or
`sm_WCP.conf`) and replaces any previous KidMixer / oem-aa-mod lines. It also
sets `NaviSupported=TRUE` and installs the AA attribute XMLs if their
certificates exist. Each file it edits is backed up once to
`/data_persist/hud-mod-backup/`. Config lives in
`/data_persist/oem-aa-mod/libpatch.conf`. A re-install keeps your edited copy
there.

## Firmware assumptions

FW 74.00.324 (NA and EU). `force_street_name` reads a fixed offset in
`svcjcinavi.so`. `install.sh` checks that file's md5 and turns the option off
on any other build.
