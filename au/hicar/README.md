# HiCar wired probe

## Resident HiCar 14.9 trial

- With `hot_keys=1`, Music and Navigation send `MEDIA` and `NAVIGATION` over HiCar's
  dock-key channel (509). The phone chooses the active or remembered app, as it does for the
  corresponding dock button. Run 024 was still on 14.7 and sent Android Play/Pause and Home.
- With `volume_popup=1`, the video viewer listens for actual CMU `VolumeStatus` changes.
  It reveals the stock GUI until 1.25 s after the last change so the native volume display
  can be seen. The stock screen can briefly cover the projection while the video keeps running.
- With `split_audio=1`, the assistant uses `SYSVR` / `vrGeneric`, navigation uses
  `Navi` / `informationNavi`, and the media player keeps its existing `MLENT` focus.
  The prompt players require transient focus and close their input after one second
  without audio. Run 024 identified the assistant bus `0x4200` and map audio on bus 0,
  usage 1. Android usage 16 and 12 also identify assistant and navigation streams.
  The daemon keeps `audio-play.log.voice` and `audio-play.log.nav` with the last session.

On a parked car, open a music app and a map app in HiCar, then switch away and check both
console keys. Turn the volume knob during music, then during an assistant answer and a map
announcement. Compare the level during music before and after each prompt. Bring back
`probe.log`, `view.log`, and the three player logs if any behaviour differs.

Probes 1–7 answered one question on the car: does a HarmonyOS 4 phone plugged into the CMU's
USB port run the HiCar control channel in **plaintext** when the car declines encryption?
Probe 7 (2026-11-27) said yes (`PLAINTEXT_OK`). Probe 8 accepts the phone's auth request and
runs **HiChain pairing** in the car's role (car run 2026-11-28: `AUTH_OK`). **Probe 9** then runs
the **DMSDP device session** with the session key, up to the phone naming the port of its
screen-projection (HiSight) server, and stops there.

Car run 013 (2026-11-30, probe 9) paired again but then the phone went quiet: no business-20
request in 20 s. **Probe 9.1** looks closer: it watches 60 s after authentication, accepts a
further control connection the phone opens during the session (probe 9 left those unanswered
in the listen backlog), keeps the frame log on the phone's interface running through the
session, and tells the user on the centre display to accept any prompt on the phone.

Car run 014 (2026-11-30, probe 9.1) showed the cause: the unit's own DHCP client (udhcpc on
usb1) took a lease from the phone (192.168.66.223) right after authentication and replaced
192.168.66.150. Probe 9 put `.150` back only before the control connection (run 012's lease
came that early), so in 013 / 014 the phone's next packets were dropped by the kernel and the
phone unplugged itself about 8 s later. **Probe 9.2** keeps `.150` (alias `usb1:1`) for the
whole session.

Car runs 015 and 016 (2026-12-01, probe 9.2): **`DISPLAY_PORT`** both times (DMSDP encrypted,
devices exchanged, the phone offered HiSight on TCP 43673 / 46853). But each time the unit
restarted about 20 s later: with the phone still attached, `rmmod cdc_ncm` blocked 11 s and the
restart came about a second after it returned, while `after.txt` was being written; the stick's
FAT was damaged (root directory entries lost). **Probe 9.3** leaves `cdc_ncm` loaded while the
phone's interface is still bound (it waits up to 15 s for the phone to drop it first), and
`start.sh` writes `watch.txt` once a second (uptime, free memory, new kernel log lines) with a
`sync` after each, so a restart leaves its last second on the stick and the FAT stays consistent.

Car runs 017 / 018 (2026-12-01, probe 9.3): `DISPLAY_PORT` again and **no restart** (the phone
dropped its USB network 10.8 s after the session; then `rmmod` took no time). **Probe 10** goes on
to **HiSight**: it connects to the projection port, negotiates, connects the video port, sends
PLAY and records the decrypted H.264 to the stick (`video.h264`, 20 s), then TEARDOWN. Nothing is
shown on the screen yet.

**Probe 10.1** runs four stages in one go (each has its own result line and can be switched off in
`hicar.conf`):

1. **display test**, before the probe and without the phone: `hicar-view` plays `view-test.hvf`
   (10 s, 800×480 H.264 baseline made by `make_view_test.py` with FFmpeg) through the unit's own
   pipeline, the one its CarPlay / Android Auto players build:
   `appsrc ! capsfilter video/x-h264 ! vpudec (low-latency, frame-plus) ! mfw_v4lsink sync=false`
   (v4l overlay `/dev/video17`; the sink sets fb0's global alpha / colour key). `VIEW_FILE` line.
2. **recording** as in probe 10 (`VIDEO_OK` …).
3. **live view** (only if stage 1 ran): after the recording the access units go through a pipe to
   `hicar-view` for `view_seconds`, from a key frame on; a unit that does not fit in the pipe is
   dropped and the feed waits for the next key frame. `VIEW_LIVE` line, `view-live.log`.
4. **audio, logged only**: the car also declares the speaker (service type 4 `speaker1`, property
   2102 = AAC with two audio buses). When the phone plays something it triggers a data session
   (`SET_PARAMETER ServiceID: speaker1 … msdp_trigger_method: OPTIONS`); the car answers 200 and
   sends `SETUP` with `client_port=32404--1` (no `TCP: 1` for HiCar 14 and older, which send UDP;
   OpenHC found they do not take the TCP way). The packets (`AB BE16 IV16 AES-CTR(RTP)`) are
   decrypted; the SSRC names the bus (low 16 bits − 1000: music 8, navigation 0) and the usage;
   the music stream's ADTS frames go to `audio.aac`. Focus messages (module 4) are logged. Nothing
   is played, and the phone stays silent meanwhile. `AUDIO` line.

`hicar-view` is its own process (a decoder or sink crash cannot take the probe down), built against
the toolchain's GStreamer 0.10.36 headers and linked to the unit's own libraries only.

Car run 020 (2026-12-02, probe 10.1): `VIDEO_OK` with the real HiCar screen recorded (800×480,
decodes cleanly), both display stages without a GStreamer error, but **nothing visible**: the
overlay (fb1, UYVY) was fed, and the unit's GUI (fb0, 32 bpp, per-pixel alpha) lies over it. The
unit's own players get a transparent GUI page. **Probe 10.2**: while `hicar-view` plays, fb0's
global alpha is set to `view_gui_alpha` (0 = the GUI fully transparent;
`MXCFB_SET_GBL_ALPHA`, `_IOW('F', 0x21, {enable, alpha})`) and switched off again at the end
(per-pixel alpha as before), also on SIGTERM / SIGINT / a crash signal; the probe turns it off once
more after the live view, and start.sh runs `hicar-view --restore-gui` if stage 1 did not end well.
If the GUI should stay wrong anyway, switching the car off and on resets it.
Car run 022 (probe 10.2): the user saw the colour bars and the live HiCar screen, and the GUI was
normal again afterwards.

**Probe 11: the knob drives the phone.** The car declares key input
(`his_uibc_capability: input_category_list=GENERIC;generic_cap_list=left_key_down, left_key_up;`)
and, during the live view (`view_seconds=60`), reads the commander from
`/dev/input/filtered-keyboard0` (the GUI reads it as a keyboard, `Multicontroller.js`: Enter =
pressed, arrows = tilted, Backspace = BACK button, M / N = turned clockwise / counter-clockwise),
grabs it (`EVIOCGRAB`, so the hidden GUI does not act on it; the kernel lets go when the descriptor
closes) and sends each key to the phone as an Android key on the input connection (the phone's
`remotectl_port`): `00 | 00 | BE16 38 | IV16 || AES-128-CTR(FF×6 || 3/4 | BE16 9 | 0 | BE16 keycode |
00 00 | BE32 meta)` (`hs_uibc_key`, checked against OpenHC's 11 key vectors). Pressed → 23
DPAD_CENTER, tilts → 19–22, BACK → 4, turns → `key_cw` / `key_ccw` (22 / 21). Every knob event is
logged (`KEYS:` lines); `KEYS` stage line in result.txt.
Car run 023 (probe 11): the knob works (210 keys, 0 failed), and the phone sent its sound for the
first time (5 streams, all ADTS AAC 48 kHz stereo; most with a 12-byte header before each frame,
`00 03 01 01 00 00 00 00 00 04 <BE16 frame length>`).

**Probe 12: the sound in the car.** During the live view the frames of one stream at a time (the
first that sends; another after a second of quiet) go through a pipe to `hicar-view --audio
entertainmentMl`, a second child: `appsrc ! aacparse ! mfw_gst_aacdec ! audioconvert ! audioresample
! alsasink device=entertainmentMl`, started with the codec library path the unit's `/etc/profile`
sets (`/usr/lib/imx-mm/audio-codec`). Before the first sound it takes the audio focus the way the
unit's own `/usr/bin/usb-audio-request` does, holding one D-Bus connection to
`com.xsembedded.service.AudioManagement` for the whole time: `openSession(busName, objectPath,
"Cabin")`, `registerAudioStream(sid, "MLENT", "MLENT", "Media", 0)`, `requestAudioFocus(sid, 0)`,
`audioActive(sid, 1)`; at the end (also on SIGTERM) `audioActive(sid, 0)`, `abandonAudioFocus`,
`closeSession`. `MLENT` (MirrorLink media) is in the unit's control logic
(`/usr/share/audio_management/audioMgr_ControlLogic_JCI.lua`) with the mixer input
`entertainmentMuxMlIn`, the softvol of the ALSA card `entertainmentMl`; nothing else on this unit
uses it. `hicar.conf` `audio_stream` / `audio_device` change the pair (e.g. `USB` +
`entertainmentUsb`), `audio_stream=-` takes no focus, `audio_play=0` only records. Log
`audio-play.log`, `PLAY` stage line. Offline: the D-Bus calls against `fake_am.py` (the unit's
method signatures) on a private bus; the unit's `mfw_gst_aacdec` does not load under qemu, so the
decoding itself is first tried in the car.

## What it does

1. Waits up to 5 min for a Huawei (`12d1`) / Honor (`339b`) device and logs every USB change. If
   usbmgr switches the phone to Android accessory mode (`18d1:2d0x`), that is logged too.
2. Loads the kernel's own `cdc_ncm.ko` if it is not loaded (RAM only), and unloads it again at the
   end. `usbnet` is normally loaded already (it serves `asix`). `usb0` is CarPlay's gadget side
   (`g_iap_ncm`), not this.
3. Listens on `0.0.0.0:32400` (control), `32401` (auth), `32402` (DMSDP business 20) and `32403`
   (DMSDP control), then sends the 91-byte
   carInfo vendor request (`0x40/0x34`, index `0xA0`).
4. Waits up to 90 s for the phone to come back with a CDC NCM interface. On the first connection
   the phone asks the user to tap Connect. The probe gives that interface `192.168.66.150/24`
   (kept as alias `usb1:1` when the unit's own DHCP client replaces it, checked every 200 ms for
   the whole run since 9.2) and lets TCP 32400–32403
   in on that interface only, one iptables rule per port, removed again at the end.
5. Accepts the phone's control connection and sends the connectId. It answers version, deviceId
   and encryption with **tag 6 = 0**, and logs every frame.
6. When the phone asks for a socket for business 19 (`hicarAuth`), the probe accepts it with port
   32401. The phone connects there and the two sides exchange JSON objects:
   - **device handshake** (`oper_type` 1): the phone sends `deviceId`, `has_pin`, `usb_connection`.
     For a first pairing the car answers with its info and a fresh random 6-digit `pin_code` (the
     wired link hands the PIN to the phone; it is also shown on the centre display in case the
     phone asks for it).
   - **HiChain** (`oper_type` 3): first pairing = SPEKE over the RFC 3526 3072-bit group with the
     PIN, then an exchange of Ed25519 long-term keys under AES-GCM. A phone paired before comes
     back with `has_pin=false` and is authenticated without a PIN (STS: X25519 + Ed25519
     signatures). Both end in a 16-byte session key (kept in memory only).
7. After authentication the phone asks for business 20 (`DMSDP`). The probe accepts it with port
   32402. On that connection the phone sends a 16-byte negotiation and the car answers with the
   control port 32403. The phone connects there; the car sends a plaintext `OPTIONS`, the phone
   selects encryption (`SET_PARAMETER`, `CryptoSwitch: 222`, `aes128-ctr`), the car answers
   `200` and from then on every frame is AES-128-CTR with the HiChain session key (fresh IV per
   frame). On the encrypted channel: keep-alive `GET_PARAMETER` both ways once a second, time
   sync, device info 101 (each side once), service request 104 answered with the car's display
   service 102 (800×480), and finally the phone's display record (module 5) with the port of its
   HiSight server. The probe logs that port and stops: no screen projection yet.
8. Every other socket request is rejected and logged.
9. (10) **HiSight**, when the phone has named its projection port (DMSDP module 5). All three
   connections go from the car to the phone (OUTPUT is open on the unit; the answers come back as
   ESTABLISHED), each bound to our 192.168.66.150:
   - control: `BE32 length || payload`. The car sends a plaintext `ANNOUNCE`
     (`encrypt_description: encrypt_list=aes128ctr;version=1`), answers the phone's ANNOUNCE with a
     plaintext 200, and from then on every payload is `IV16 || AES-128-CTR` with the HiChain session
     key. OPTIONS both ways (`hisight1.1`), the phone's capability query answered with
     `his_video_formats: codecs 1;fps 30;gop 30;bitrate 2000000;dpi 160;scr-w 800;scr-h 480;width 800;height 480`
     (no input capabilities: the touch panel is out of order), its selection, the `SETUP` trigger,
     our `SETUP`, whose answer names the video port;
   - video: `BE32 length || RTP` (PT 96), the payloads of a frame joined into a PES by the marker
     bit; the PES header is plaintext, the H.264 elementary stream after it `IV16 || AES-CTR`;
   - PLAY once the video connection is up; empty `GET_PARAMETER`s from the phone are its keep-alive.
   The access units (Annex-B) go to `logs/NNN/video.h264` for `hisight_seconds` after the first
   frame (at most `hisight_max_mb`), then the probe sends TEARDOWN.
10. (9.1) The control port keeps listening during the session: up to 3 control connections, each
   answered like the first (connectId, handshake, socket requests). The frame log on the phone's
   interface (first 600 frames) runs on through the session; the known TCP connections show only
   their SYN / FIN / RST there and are counted, everything else (other ports, UDP) is logged with
   its payload (first 96 bytes; nothing of ours, no key or PIN, travels there).

The pairing record (the unit's Ed25519 identity and the paired phones' public keys) is kept on
the stick in `cphud-hicar-probe/state/hichain.dat`. Delete it to make the phone pair again. The
log never contains the PIN or a key.

The result code is the first word of `result.txt`, and the centre display shows it in words:

| Code | Meaning |
|---|---|
| `VIDEO_OK` | HiSight negotiated and video frames arrived: size, frame and key-frame counts, SPS/PPS, bytes written to `video.h264` |
| `VIDEO_NONE` | HiSight negotiated and PLAY accepted, but no video frame came |
| `HISIGHT_FAILED` | the HiSight negotiation ended in an error or did not reach PLAY (the text says where) |
| `HISIGHT_NO_CONNECT` | the phone named a projection port, but the car could not connect to it |
| `DISPLAY_PORT` | DMSDP encrypted, devices exchanged, and the phone named its HiSight (projection) port (`hisight=0`) |
| `DMSDP_OK` | DMSDP encrypted and devices exchanged, but no HiSight port (`display=0`, or the phone did not offer it) |
| `DMSDP_FAILED` | the device session ended in an error (the text says where) |
| `DMSDP_NO_CONNECT` | business 20 accepted, the phone did not connect (to 32402, or to the control port 32403) |
| `AUTH_OK` | HiChain authentication passed and the phone did not ask for business 20 (or `dmsdp=0`) |
| `AUTH_FAILED` | the auth connection ended in an error. `HiChain error N on our side` = we refused (17: PIN proof wrong), `phone reported HiChain error N` = the phone refused, `not paired with this unit` = the phone wanted a PIN-less reconnect but `hichain.dat` does not know it |
| `AUTH_NO_CONNECT` | business 19 was accepted, but the phone never connected to port 32401 |
| `PLAINTEXT_OK` | plaintext socket request for business 19 that was not answered (`pair=0`) |
| `PHONE_ENCRYPTED` | the phone sent encrypted frames after we declined |
| `PHONE_CLOSED` / `NO_REQUEST` | the handshake was answered, then the phone hung up or went quiet |
| `NO_CONNECT` | the USB network came up, but no TCP connection followed |
| `AOA` | usbmgr kept switching the phone to Android accessory mode (`18d1:2d00`), which tears the USB network down. Since au-0.3.10 the usbmgr hook stops this |
| `NO_NCM` | the phone did not become a network interface |
| `CARINFO_FAILED` / `USB_DEBUG` | the control transfer failed / USB debugging is on (pid `5000`) |
| `NO_DRIVER` / `NO_PHONE` / `ERROR` | see the log |

`hicar.conf` sets the ports, `pair` (0 = probe 7 behaviour), the envelope `auth_version`
(`A_0`, as the published receiver uses), the `brand` shown on the phone, `dmsdp` (0 = probe 8
behaviour), the device `name`, the declared `display` (800×480, dpi 160, 30 fps, density 1.0),
and the waits.

## Code

| File | What |
|---|---|
| `probe.c` | USB, network, firewall, control channel, the auth connection, the pairing file |
| `nearby.c` | control-channel frames, TLVs, carInfo, socket request / accept / reject |
| `hc_auth.c` | the auth connection's JSON envelope (`oper_type` 1 handshake, 3 HiChain) |
| `hichain.c` | HiChain in the car's role: PAKE (bind), key exchange, STS (reconnect), error notices |
| `hc_crypto.c` | SHA-256/512, HMAC, HKDF, AES-GCM, AES-CTR, 3072-bit MODP, X25519, Ed25519 (on mbedtls bignum) |
| `hc_json.c` | small JSON reader/writer (case-insensitive lookup like cJSON) |
| `dmsdp.c` | DMSDP: business-20 negotiation, control frames, OPTIONS / encryption, keep-alive, time sync, device and service records |
| `hicar-view.c` | (10.1) H.264 on the screen with the unit's own GStreamer (VPU decoder, v4l overlay sink) |
| `make_view_test.py` | (10.1) the display test clip `au/usb/hicar-probe/view-test.hvf` (FFmpeg testsrc2) |
| `hisight.c` | HiSight: control framing and AES-CTR, the control-message parser (with the real phones' quirks), capabilities, ANNOUNCE / OPTIONS / GET / SET / SETUP / PLAY / TEARDOWN, the RTP/PES video depacketizer |
| `mbedtls/` | Mbed TLS 3.6.2 subset, unchanged (see `mbedtls/README.md`) |

## Build, test, package (WSL)

```sh
sh au/hicar/build.sh test     # nearby 239, crypto 188 (RFC + OpenSSL cross vectors),
                              # HiChain 102 (C-library vectors byte for byte, 38 edge cases, envelope),
                              # DMSDP 32 (OpenHC cross vectors: the whole TCP session byte for byte),
                              # HiSight 1704 (OpenHC vectors: 21 control conversations byte for byte,
                              # 29 video cases, 190 parser entries, capability answers / selections),
                              # end-to-end 150 (fake phone with its own Python HiChain and DMSDP halves:
                              # pairing, reconnect, wrong PIN, unknown phone, no auth connection, DMSDP
                              # with / without display, no DMSDP connection, dmsdp=0,
                              # second control connection after auth, cdc_ncm unload wait,
                              # HiSight: negotiation, 12 encrypted frames recorded byte for byte;
                              # 10.1: live view through a stand-in viewer, audio over TCP and UDP
                              # with two buses, the music recorded byte for byte), stick 27
sh au/hicar/view.test.sh      # hicar-view (ARM) under qemu: unit libraries, no-VPU exit, the push
                              # loop with identity / fakesink, --gui-alpha / --restore-gui without
                              # /dev/fb0 (also run by build.sh qemu)
sudo sh au/hicar/test_probe.sh au/hicar/out/hicar-probe-host   # + root: dummy usb9, firewall rules,
                              # phone in a network namespace behind veth usb9: the address is
                              # replaced right after auth (like udhcpc), DMSDP must still run
                              # (9.1 fails it exactly like car run 014), session frame log
M3TOOLCHAIN=~/m3-toolchain sh au/hicar/build.sh arm
sh au/hicar/build.sh qemu     # the ARM build under qemu-arm with the CMU's own glibc: crypto and
                              # HiChain vectors, and the end-to-end network tests incl. pairing
SH="qemu-arm -L ~/aa-sim/root ~/aa-sim/root/bin/busybox sh" sh au/hicar/stick.test.sh au/hicar/out/hicar-probe-host
M3TOOLCHAIN=~/m3-toolchain sh au/tools/package_hicar_probe.sh   # dist/cphud-hicar-probe-<n> + .md5
```

mbedtls is built with `-fno-strict-aliasing`: the toolchain's gcc 4.9 at `-O2` otherwise
miscompiles GHASH in `gcm.c` (wrong GCM tags on ARM only; `test_crypto-arm` catches it).

Write it with `au\tools\make_usb.ps1 -Drive <X>: -Source dist\cphud-hicar-probe-<n>`. It must go on
**its own stick**: the writer refuses a stick that holds a HUD package.

## On the car

1. Switch the CarPlay box to **wired**, and switch **USB debugging off** on the phone.
2. Insert the stick with the unit running. The probe waits until 60 s of uptime, then shows the
   steps.
3. Plug the phone into the port the iPhone normally uses. Tap **Connect** on the phone if it asks.
   If the phone asks for a code, enter the one on the centre display.
4. Wait for the RESULT note, then pull the stick. Logs are in
   `cphud-hicar-probe/logs/NNN_<date>/`: `probe.log`, `result.txt`, `before.txt`, `after.txt` and
   `carinfo.bin`, (9.3) `watch.txt` and (10) `video.h264`. The phone will still say the connection
   failed in the end: the probe records the projection for 20 s and then ends it. On the PC:
   `ffprobe video.h264` / `ffplay video.h264`.

## Sources

Protocol facts come from [GGBondLab/OpenHC](https://github.com/GGBondLab/OpenHC) (`core:nearby`,
`core:auth`, `platform/usb`), from [huducat586/hicar-android-receiver](https://github.com/huducat586/hicar-android-receiver)
(which vendors OpenHarmony `security_deviceauth` / deviceauth_lite, Apache-2.0) and its upstream
[Aki894/CarLink](https://github.com/Aki894/CarLink). The code here is written from those facts; no
vendor code or constants are used, and nothing needs the unpublished nearby key material (the
car declines encryption). Test vectors: see `vectors/README.md`.

Car run 024 (probe 12): no sound. The phone opened its audio session, sent nothing for 10 s (no
music was playing) and closed it (TEARDOWN, CLOSE), and never opened another one; and the player
said `cannot create mfw_gst_aacdec` on the car too. **Probe 12.1**: `audio_pcm=1` asks for PCM in the
audio SETUP (`Codec: 0`, which is what the phone's own `ParaAudio` names) and plays it as S16LE
48 kHz stereo straight through `audioconvert ! audioresample ! alsasink` (no decoder; a payload that
is still ADTS is logged and not played); the player's stderr with `GST_DEBUG=*:2` goes to
`audio-play.log`, and when the decoder cannot be created it lists the registry's audio plugins.
`record_live=1` keeps `video.h264` going through the live view; `view_test=0` skips the colour bars.

**Probe 12.2** (one car run tests as much as it can):
- The decoder: 12 and 12.1 asked GStreamer for `mfw_gst_aacdec`, the plugin's *file* name. The
  elements are `beepdec` (libmfw_gst_beep.so) and `mfw_aacdecoder` (libmfw_gst_aacdec.so); both decode
  run 023's AAC under qemu (12 frames, 12288 samples). `hicar-view --decoder` takes a list
  (default `beepdec,mfw_aacdecoder`), and a player that cannot start says `RESULT SETUP_FAILED: ...`.
- Codecs in turn (`audio_codecs=aac,pcm`): the next one after a data session that brought nothing, or
  when the unit cannot decode AAC. The decision is taken in dmsdp's `io.audio` hook, before the
  next SETUP goes out (a TEARDOWN and the next request can arrive in one read).
- The player starts with the first sound during the live view, in the mode the data needs (ADTS: AAC,
  otherwise PCM when PCM was asked), and restarts when that changes. Outputs are paired lists
  (`audio_stream=MLENT,USB`, `audio_device=entertainmentMl,entertainmentUsb`): the next pair after a
  player failure; holding the knob's BACK for 1.5 s switches by hand (a short BACK still goes to the
  phone, on release). The player follows a stream that (re)starts (the phone changes SSRC as it goes).
- Every stream is recorded on its own (`audio-SSRC.aac` / `.pcm`, 12-byte header removed).
- `view_seconds=300`, `hisight_seconds=5`; `rounds=2` in start.sh: after a VIDEO_OK round the user
  unplugs and replugs the phone and the probe runs again into the next run folder (a reconnect).
  `load.txt` (every 5 s: load, temperatures, top) and `plugins.txt` (`hicar-view --plugins`, first round).
- The result line: `PLAY <state>: N AAC frame(s) and M PCM chunk(s) to K player(s), ...; players:
  AAC@MLENT PLAYED 123; ...; sessions: AAC 0, PCM 456`.

Car run 025 (probe 12.2): 300 s live view, knob fine, no sound. Every music payload is
`00 03 01 01 00 00 00 00 00 04 | BE16 L | L-byte ADTS frame | 4-byte tail` (tail `08 00 00 00` on the
music stream); 12.2 took L for the rest of the payload, never matched, and fed AAC to a PCM player
(`buffer of wrong size`, 8 players). The phone ignores `Codec: 0` and sends AAC anyway. The typed
`openSession` was refused (`openSession`); the unit's own libjciamclient.so goes through
`Request(methodName, JSON)`. The grab of filtered-keyboard0 also swallowed HOME (102) and E / R / T
(18-20: music, navigation, favourites). Round 2 waited for an unplug while the phone had already
re-enumerated by itself, and was skipped.

**Probe 12.3**: `au_unwrap` takes the frame out of header and tail (for playing and for the
per-stream files, which are plain ADTS now); `audio_codecs=aac`; hicar-view 4 logs the D-Bus error
name and, when the typed `openSession` fails, does the focus with `Request` + JSON
(`{"busName","objectPath","destination"}`, then `registerAudioStream`, `requestAudioFocus`,
`audioActive`, and back); HOME / E / R / T end the live view at once (`KEYS ...; left by a unit
button`, and start.sh then runs no second round); round 2 starts right after round 1's note.

Car runs 026 / 027 (probe 12.3): 026 was cut short by the phone and the stick dropping together ~2 min
after power-on (USB power, it seems); 027 played 2040 AAC frames through beepdec to alsasink
(entertainmentMl) for 45 s without an error. The manager answered `Request("openSession", JSON)`
(session 39) but refused the next calls with `ERR_ARG_TYPE`. **Probe 12.4** (hicar-view 5) uses the
types of the unit's `/usr/bin/audioMgr.lua`: `focusType` `"permanent"`, `requestType` `"request"`,
`playing` `true` / `false`; and it answers the manager's calls back to our busName / objectPath
(logged as `AM calls us: ...`; `Request` gets `"{}"`). The `XM_SerialNumber_Response` broadcast
(every 2 s) is no longer logged.
The user wants the unit's buttons to work in HiCar as in CarPlay (HOME to HiCar's home, music /
navigation to HiCar's apps), not to leave it: 12.4 sends them to the phone as Android keys,
`key_home=3` (HOME), and E / R / T (music / navigation / favourites, order unknown) as test codes
209 (MUSIC), 85 (play / pause), 84 (SEARCH); `-1` gives back 12.3's "leave HiCar".

Car runs 030 / 031 (probe 12.4): the audio focus is granted (session 43: `granted` / `gained`, and
`lost` after the end), 14128 AAC frames played. Music = E (18): 209 MUSIC opened Spotify outside
HiCar; navigation = R (19); steering wheel voice = 34 (G), hang-up = 45 (X). OpenHC has no
car-to-phone command to open a kind of app, start the assistant or answer / hang up. **Probe 12.5**:
music -> 85 (play / pause), navigation -> 3 (HiCar's home), favourites not sent, and `key_map`
(`linux:android,...`, default `34:231,45:6`: voice -> VOICE_ASSIST, hang-up -> ENDCALL).

Car run 032 (probe 12.5): answer = 44 (KEY_Z), hang-up = 45 (KEY_X) ends a call, but with no call
ENDCALL turned the phone's screen off (a long one opened its power menu); VOICE_ASSIST opened the
phone's own assistant chooser. The phone reports module 1 504 `{"callState":N}` (0 idle, 1 ringing,
2 in a call) and 505 `{"voiceState":N}`. **Probe 12.6**: dmsdp keeps those (`PHONE STATE ...`); the
wheel keys go by them: answer -> 5 only while ringing, hang-up -> 6 only while ringing / in a call,
-> 4 (BACK) while the assistant is on, else nothing; voice key not sent (`key_answer`, `key_hangup`,
`key_hangup_voice`, `key_voice`). HiCar's in-car assistant (and call audio) needs the car's
microphone: the phone asks for it as ServiceID `mic1`, ServiceType 2 (not declared yet).

**Probe 13** (the car's microphone, offline-tested, not on the car yet): the device info says
`"5002": true` and the phone's service request (mask 0x33f, bit 2) is answered with service type 2
`mic1` (48 kHz). The data session is the one CarLink's HiCar code implements (`Aki894/CarLink`,
`app/src/hicar/dmsdp.rs` / `uplink.rs`): the phone's SET_PARAMETER trigger OPTIONS -> 200 and the
car's own OPTIONS (Simple 0, the crypto offer) -> SET_PARAMETER CryptoSwitch (200, CryptoVer 1) ->
AudioParameter (200) -> SETUP with its client_port (200, server_port = the audio port) -> PLAY (200).
Then the car sends from UDP `audio_port` `AB BE16 IV16 AES-CTR(RTP 80 60 seq ts SSRC 1100 | one ADTS
frame)`, AAC-LC 48 kHz stereo, ts on the phone's 90 kHz clock (offset from its time sync); plain
ADTS, no 12-byte bus header (the phone's own non-bus stream 0x103eb has none either). The unit has
no AAC encoder (GStreamer: MP3 / video only; libavcodec 54 without one; AirPlay's AAC-LC decodes
only), so VisualOn's vo-aacenc is built in (`aacenc/`, Apache-2.0, C only, `-fwrapv` needed by its
saturating arithmetic), 64 kbit/s, the mono capture on both channels. Capture: `mic_cmd`
(`arecord -D {dev}`), `mic_device=mic,mic_hw` in turn. Logs: `MIC ...` lines with the level every
second, the `MIC <state>` result line, `mic.aac` (what was sent, plays on a PC), `mic.log`, and
start.sh's `mic-check.txt` (2 s from each device before the phone). `test_mic` checks the encoder,
packet, clock (CarLink's vectors) and meter; `mic_check.py` decodes the encoder's output with FFmpeg
(SNR about 48 dB; the ARM build's output is byte-identical); the fake phone runs the whole session.
Not done: modemMic / modemSpeaker (mask 256 / 512, cellular call audio over HiCar), echo cancelling.

Car runs 034-036 (probe 13): the mic1 session works on the real phone. Xiaoyi heard and recognised
the user (036: speech at -34 to -37 dBFS rms, -17 dBFS peak through `mic`, no extra gain needed;
034's -41 dB was the DC offset of a quiet cabin with nobody speaking). The phone also opens mic1
while a call rings, but not during the call itself (the call's audio does not go through HiCar).
Keys on filtered-keyboard0: favourites T = 20, music E = 18, navigation R = 19, HOME 102, back 14;
the wheel's previous / next track give no events there. **Probe 13.1**: pulling the phone or the
stick left the last picture frozen with the unit's GUI hidden (the run noticed the phone only through
the 10 s keep-alive, and the live view kept it going for its 300 s). Now every 0.5 s the phone's
interface, the keep-alive and the run's log folder on the stick are checked; any of them gone ends
the live view (the viewer gets SIGTERM and gives the GUI back), the sound and the microphone at
once (`LOST: ...`, `VIEW_LIVE ...; ended early: ...`).

**Probe 13.2** (HiCar's navigation metadata, from the phone's HiCar 14.2.0.400 APK: MetaDataAbilityImpl
/ NavDataShareImpl): once the phone's device info is in, the car sends a module 1 type 514 record
`{"RequestAAData":4}` (bits: 1 media, 2 call, 4 navigation, 8 calendar, 16 weather, 32 intelligent,
64 IoT, 128 phone), again every 5 s until answered (4 at most). The phone answers on 514 with
`{"ResponseAAData":…,"NAVIGATION":true|false,…}`; navigation is granted only to model ids in its
`NavigationMetadataController.NaviMetadataDevice` list (built in: 0004CC06/07/08, 00049302/03/04; the
cloud may change it). The 13.2 attempt with 0004CC06 failed to establish USB. The probe
retains its type 527 diagnostic reader for earlier experiments.

### Probe 14.18 / experimental resident 14.22

The first 14.21 car session reported 374 navigation records and no recognized
turns. The cause remains unconfirmed. Version 14.22 validates and skips large
IntersectionView byte arrays before applying the 8 KiB metadata limit. The
frame limit and glyph thresholds are unchanged. Look for `NAV 517 skip=` in
`hicar/last/probe.log`. Repeated skips with the same reason and silhouette
are sampled every 30 records. An unknown decoded icon includes 16 rows of
four hex digits each, with the leftmost cell in bit zero. The skip messages
contain no road names or raw navigation payloads.

Petal Maps on HiCar 14.2.0.400 sends navigation on a separate TCP stream. The phone
accepted USB model 00049302 and saved consent for that vehicle. Changing the model
changes the device ID, so expect a new PIN and a permission prompt on the projected
display. The profile in `nav-hud.conf` selects 00049302 and keeps the old model as a
fallback. The old profile can still require a physical replug or restoring the previous
configuration. The experiment is off by default in the binary. Set `nav_hud=0` to
disable its socket and HUD output, and `nav_meta=0` to stop asking for metadata too.

With `nav_hud=1`, after a positive 514 response the probe sends hardware commands 2
(addresses) and 6 (support), then renews the subscription. The phone offers a TCP
port in command 5. The probe connects from the car address and returns its source port.
`nav517.c` validates AES-GCM records of type 517 using the session key and processes
only Petal guidance. The optional `--nav-out` file contains location data and is
unnecessary for resident use.

`petal.c` uses the alpha channel of square RGBA PNGs to compare a 16 by 16 occupancy
grid with nine templates. At most four cells may differ and the runner-up must be at
least eight cells farther away. The road and metre distance go through the same
formatter as CarLife. The HUD clears on unknown images, removal, navigation stop,
lost authorization, disconnect or five seconds without valid guidance. Roundabouts,
forks and lane guidance remain unsupported. Only the right turn has a live phone
sample. The other directions have offline tests.

Run from this directory in Linux or WSL. The last command uses an isolated D-Bus.

```sh
sh build.sh test
sh build.sh arm
sh build.sh qemu
python3 test_nav_bus.py
sh test_nav_projection.sh
```

An optional capture argument to `test_nav_bus.py` replays timestamped JSON via
loopback, with a synthetic session key. The harness also injects a damaged tag at
the end and expects rejection. To regenerate only the classification features,
run `python3 petal_features.py /path/to/petal.apk /tmp/petal-samples > /tmp/features.inc`
with librsvg and Cairo installed, compare the output with `petal_features.inc` and
review new shapes before changing the table. Keep rendered samples local.
The projection test runs a simulated handset on loopback and a stand-in viewer.
It verifies the ARM executable's handshake, video and HUD concurrently. It cannot
exercise the CMU's VPU, system load or real service bus.

### 14.21 performance logging

The resident supervisor samples Linux counters at probe startup and every five
loop seconds, including pairing and projection. Use differences in `uptime_s`
for actual intervals. Align `session_s` with the relative time in `probe.log`.
The first CPU interval, unavailable values and new processes use -1. Ignore
those values when averaging. CPU is a percentage of the whole machine. Busy
CPU excludes idle and I/O wait. The probe and the combined hicar-view players
are reported separately. Summed RSS can count shared pages more than once.
On older kernels without MemAvailable, use free, cached and buffers alongside
RSS rather than interpreting low free memory alone as a leak.

RAM files `perf.csv` and `perf-prior.csv` hold the current and preceding
30-minute sections. The usual snapshots copy them to flash every 60 loop
seconds and on normal exit. The last five sessions are kept (8 MB at most):
`.prev` is the one before, then `.prev2` to `.prev4`. `session.txt` gives each
session's kind, length and result. Short sessions that never showed a picture
are dropped before the others.
A same-version USB check exports these under `cphud-au/logs/NNN_*/hicar/`
and `hicar/last/`. Leave the session running at least a minute for a snapshot.
After a normal disconnect, insert the stick to collect the final counters.
An unplanned shutdown can lose the last interval since the flash snapshot.
