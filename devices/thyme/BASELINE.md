# THYME clean-main RAM baseline

This file pins the inputs for hardware comparisons. A result only describes this
exact source revision and artifact set; do not mix a clean-main kernel with an
experimental kernel or with an older resident system image.

## Source

| Item | Value |
|---|---|
| Branch | `main` |
| Verified functional source | `b3c0cae` (`Merge upstream main (87bf485)`) |
| Worktree | clean after this baseline update |

The kernel now includes the promoted panel timing sequence (F0/B4 long writes
and 2f/26 short packets, with the framebuffer clamped back to 60 Hz if the
sequence is rejected), the opt-in-then-default QCA6390 3 Mbaud transport, the
upstream Metal/CoreAnimation merge and THYME's existing board drivers. The
user-space image keeps Simplified and Traditional Chinese resources, overlays
the Apple Bluetooth HAL extracted locally from the matching IPSW, and rebuilds
the UI from the IPSW sources. The user-space image again carries the THYME
QCA bootstrap responder (`umi_bluetool`), the `com.hakios.scname` job, the
Bluetooth launch set, and the ADSP/haptic/camera firmware rules; without them
`bluetoothd` never opened the H4 transport. The QCA responder now starts at
boot before `bluetoothd` (`mkjobs.py` RunAtLoad). The framebuffer re-announces
the panel rate after the THYME timing switch, so CoreAnimation follows the
90 Hz panel without the `fb_ca_hz` override. Upstream main `87bf485` is merged
with the Metal-on-Vulkan/Turnip path opt-in; the THYME device layer and the
daily-driver path are unchanged. Vendor firmware and local Wi-Fi input remain
Git-ignored.

## RAM artifacts

| Artifact | SHA-256 |
|---|---|
| `devices/thyme/prebuilt/xnu-usb.img` | `2d662c991a5abacc9f229d3b9d556665959fbda16ec2887f357b7dea56400e10` |
| `devices/thyme/prebuilt/SILICIUM_UEFI.fd` | `3837561780bf4edd37a7818ba737cd0b91c9a1804d7442eeeff6a2304f8af55d` |
| `xnuloader/loader-thyme.efi` | `7bc139e4b1e4d8fc185a909ff516a5c6a5b737558ece862b30b88bf5891d46cb` |
| `devices/thyme/prebuilt/system.apfs` | `4f0f3f8b1ba017ed96016883127761ea65c7d070be791fb49789c2fdace5ab48` |
| `out/thyme-boot/root-wirelessfull.apfs` | `b7e0f382b240add0356c954259a28a7383ca653f58e5b471f6f331f3cfba2cf4` |
| `out/thyme-boot/root-language.apfs` | `b704a687d8c6edd7d4a257a003c379222cc93648d0d55a20e1b8c01abde05b0a` |
| clean-main `hakios-kernel` | `97fcecd0be88ffae68ae52faeee51969cb289d9da58357e4c019992be4214610` |

The kernel binary hash changes when build metadata changes. The scenario is a
local, Git-ignored RAM test image; its hash pins the tested bytes without
committing test credentials or other private data. The source commit, clean
worktree, build log and artifact hashes above must all be recorded for a
hardware run.

`devices/thyme/ram-baseline.conf` is the machine-checked copy of these local
artifact hashes. `ram-regress.sh` refuses to boot different bytes unless
`ALLOW_NEW_BASELINE=1` is explicit, and a verified new candidate must update
that manifest in the same commit. The manifest also hashes the complete
effective boot-argument string, including `RAM_EXTRA_ARGS`, so a focused test
cannot silently disable `wifi`, `bt` or another subsystem.

## Recorded boot arguments

These values describe the historical pinned artifacts above. The
current development launch profile uses the lower thermal thresholds
in [ram.args](ram.args). A new canonical regression baseline needs
fresh hardware acceptance before its hashes replace the historical pins.

```text
touchscreen=1 buttons=1 umi_touch=1 umi_keys=1 bootcpu=7 cpus=7
cpufreq=1 thermal=1 thermal_stop=95 battery=1 adsp=1 sound=4 mic=4
haptic=5 umi_haptic=5 wifi=1 bt=1 touch_lat=1 gpu=1 fb_hz=90
```

`system.apfs` is loaded once with `./xl ramdisk`; the scenario image is passed
as `XL_RAMDISK`. The only canonical RAM regression entry point is:

```sh
devices/thyme/ram-regress.sh
```

The script selects the THYME ADB serial, boots the pinned UEFI-capable image,
uploads the system image, checks every input against `ram-baseline.conf`,
uses the complete `ram.args`, and runs `root-wirelessfull.apfs`.

## Bluetooth launch regression and fix (2026-11-04)

The canonical `202218` image did not contain `/redwood/bin/umi_bluetool` or
`com.hakios.scname`. The official-main rebuild regenerated stock
`com.apple.BlueTool`, which printed `Device not open yet, use 'device' to open
it.` and exited with status 1. `bluetoothd` started and read the local MAC, but
it never opened the H4 transport: the log had zero `H4 client connected` and
zero `iOS HCI opcode` lines, and Bluetooth Settings stayed on its spinner.
The earlier `210532` run had used the legacy image with both services, which
is why that evidence was not true of the canonical bytes.

The fix (`3d05f04`) ports `umi_bluetool` and `scname` from the device overlay,
points `com.apple.BlueTool` at the responder when the build put it in the
root, adds the Bluetooth job set to `BLUETOOTH=1` builds, and restores the
ADSP/haptic/camera firmware and THYME S5KHMX table rules that the previous
image carried.

The verified cold RAM run `logs/214226-run.log` used scenario `bfb90a58`:

```text
UMI BlueTool: listening for the QCA bootstrap contract
UMI BlueTool: command=RunBuiltinScript script=boot result=0
UMI BlueTool: command=RunBuiltinScript script=init result=0
UMI BT: H4 client connected uid=501 unit=1
UMI BT: transport status=0x41000 ... le-events=315 le-reports=315 ... le-named=66
```

There are zero `H4 transport fault` lines. The Bluetooth screenshot shows the
switch on, the footer `This iPhone is discoverable as "HakiOS Mi 10S"` and
`OPPO Enco Free4` connected in MY DEVICES. The Wi-Fi screenshot still shows
the joined `1701` network and nearby access points, so the rebuilt image did
not trade one radio for the other.

| File | SHA-256 |
|---|---|
| `logs/214226-run.log` | `257d572577e85fafd10a9e09ea54d6aad387b4dce0a72ec83e8980b7465c5952` |
| `logs/wirelessregress-wifi.png` | `25750480fb125d4c0ef27b0163d7ab7205b1c12cbd9c14b6a1eb19862666f200` |
| `logs/wirelessregress-bt.png` | `91a5fd8a34a8d59c9b698614a6b5ebefd6fcfae6a40703a7fab69f4258dacbfe` |

This makes discovery and controller operation PASS again on the canonical
image. HFP/SCO, AVRCP controls and a deliberate Bluetooth off/on recovery
remain separate checks.

## 90 Hz UI and Bluetooth launch order (2026-11-05)

The framebuffer now re-announces the panel rate after the THYME timing
sequence is accepted. CoreAnimation follows the 90 Hz panel without the
`fb_ca_hz` override: the jiggle animation presented 452 frames in 5.008 s
(11.1 ms median between shown frames), where the same animation before the
fix presented 300 frames per 5 s. The `mkjobs.py` BlueTool job starts the QCA
responder with RunAtLoad before `bluetoothd`; the temporary btstart restart
helper was withdrawn.

The canonical cold RAM run `logs/111252-run.log` (kernel `3746671b`, image
`1a8a9cf4`, args as above) reports:

```text
UMI BT: transport status=0x41000 ... le-events=... le-reports=83 ... le-named=12
lx: station driver join returned 0        (twice)
192.168.0.102 ... tcp connected ... interface: en0
hakios-gl: 733 frames
```

There are zero `H4 transport fault` lines and no kernel panic. The Wi-Fi
screenshot shows the join and nearby networks; the Bluetooth screenshot shows
the switch on and the discoverable footer, with no known device present in
this run. HFP/SCO, AVRCP, the microphone and automatic reconnect remain open.

| File | SHA-256 |
|---|---|
| `logs/111252-run.log` | `d1f9bb3df5d75247dd18dff136c03a3f175d80d7ac6a5ede3baa19c2bd9c58c2` |
| `logs/wirelessregress-wifi.png` | `036d08e5f72f026c88402cf9be4a8e46580d338c28588cb91332c1537a689381` |
| `logs/wirelessregress-bt.png` | `f51da0f1679d484ca3bf10cb049048a87a87de9c7f64c5a8caaf7cf0106a6387` |

## Upstream main merged (2026-11-05)

Upstream main `87bf485` is merged: Metal on Vulkan/Turnip, 120 Hz and
wallpaper-freeze options, the screen-class and `fb_beam` knobs, and their
tools and documentation. The Metal path stays opt-in (`TURNIP=1 M2V=1`,
`metal_m2v=1`). The merge keeps the THYME 90 Hz re-announcement and guards
upstream's `fb_beam` probe so it returns before reading the DSI interface on
the command-mode THYME panel. The GL-only build keeps `libOSMesa` in the
small image; the large-file move runs only for TURNIP/M2V builds. HakiosMetal
is linked with the Mesa AIR archives, built here with ninja in
`xnu-deps/build/mesa/build-softpipe-freedreno`.

The canonical cold RAM run `logs/114117-run.log` (kernel `97fcecd0`, image
`b7e0f382`) completed two Wi-Fi joins with DHCP `192.168.0.102`, Safari TLS,
85 LE reports (15 named), 735 `hakios-gl` frames, zero H4 faults and no panic.
The jiggle run `logs/115200-run.log` presented 452, 451, 451 and 451 frames
in four consecutive five-second windows (90 fps, 11.1 ms median), 1022
`hakios-gl` frames, and printed `fb_beam stays off` at 173.9 s.

| File | SHA-256 |
|---|---|
| `logs/114117-run.log` | `2f95c123e6add2e6cc8babe96bb68f0ad17784a3eef6a0309f8bc6e78e3cb4dc` |
| `logs/115200-run.log` | `b3e9e2bd773e8084a192b0d8e4312ca9139607f07b878639538a9647d56dc573` |
| `logs/jiggle-gl.png` | `cb4fccec06dee608a189a2cc3d5b925f631ced498dadf5b53353098b73b4a4a3` |

## Current verified run

The promoted 90 Hz run at `logs/200350-run.log` (kernel `93b5a4f9`, scenario
`d33d40e5`, args as above) reports:

```text
display: THYME panel timing 90 Hz seq=0 (ok), framebuffer rate 90 Hz
display: THYME brightness ready: DSI_CTRL=0x1f5, 600 permille -> level 2463 (ok)
UMI BT: loading htbtfw20/htnv20 at 3000000 baud
bluetooth: Got local-mac-address: ...
```

The user confirmed on the physical phone that the full-sequence UI is smooth
with no dropped frames. If the panel sequence is rejected, the display driver
keeps `hakios_panel_refresh_hz` at 60 and the framebuffer falls back to 60 Hz,
which avoids the late-swap ghosting seen while the panel had not switched. The
INTF TE/frame-counter block remains unsafe on THYME (`fb_measure=1` and
`display_probe=1` must not be used); the panel's actual TE rate is inferred
from the user-visible result rather than that block.

The earlier GPU-enabled cold RAM run at `logs/024949-run.log` completed:

- the `com.hakios.scname` boot job automatically published the local name;
- `gpu=1` initialized the THYME Adreno 650/GMU path and kept `HakiosGPU`
  running; the window server submitted more than 760 `hakios-gl` frames with
  no softpipe fallback;
- the Bluetooth controller and host moved from 115200 to 3 Mbaud before patch
  download and stayed up without an H4 fault or TX timeout;
- a WPA2 association, CCMP pairwise/group key installation and DHCP address
  `192.168.0.103`;
- Wi-Fi off, interface removal, Wi-Fi on and a second full association;
- DNS, TCP and TLS traffic through en0;
- Bluetooth scanning and Settings navigation.

The Wi-Fi screenshot shows the radio active and Safari on `example.com`; the
Bluetooth screenshot shows Settings discovery. The kernel log records both
CCMP key installations and both successful associations. The same run has
`FD650`/`THE GPU STAYS ON` and zero `softpipe` occurrences.

A focused animation run at `logs/041711-run.log` presented approximately
60 fps during the home-screen edit-mode animation (`302/301/301/301` frames in
four consecutive five-second windows). This confirms frame pacing at the
panel's current 60 Hz mode. The later softpipe context occurs only after the
run deliberately hands the GPU back for shutdown, not during active use.

A focused Bluetooth-audio run at `logs/231436-run.log` waited for the paired
headset to appear, then observed:

```text
sound_test: awaitbluetooth: BluetoothA2DPOutput after 125 s
sound_test: route:   BluetoothA2DPOutput "..." (...-tacl)
sound_test: a tone ... AudioQueueStart: 0
sound_test: 144000 of 144000 frames handed over
sound_test: route:   BluetoothA2DPOutput "..."
```

At 115200 8N1 this route produced continuous hoarse, crackling audio. The
11.5 KB/s transport is below normal encoded A2DP throughput. Linux `hci_qca`
uses a 3 Mbaud operational speed, so the THYME driver now sends
`0xFC48(0x0E)`, waits 300 ms, changes the QUP root to 48 MHz and uses a
16x-sampling divider of one. The NVM HCI tag is updated at the same time.

With that path active, the user confirmed both a ringtone and ordinary
Bluetooth audio were clean. A2DP audible quality is PASS at 3 Mbaud. The
default is now 3 Mbaud; `bt_baud=115200` remains as an explicit rollback.
One later default-speed run did not reconnect the headset within 150 seconds,
so automatic reconnect remains an independent open item.

AVRCP transport controls, HFP microphone/SCO, Bluetooth-off/on recovery and
deliberate reconnect remain to be confirmed separately.

`AVAudioSession` still rejects explicit `AllowBluetooth` and
`AllowBluetoothA2DP` category options with `OSStatus -50`, even though the
system-selected route is A2DP. That API gap remains open for applications that
request those options themselves.

| Evidence | SHA-256 |
|---|---|
| `logs/024949-run.log` | `291723a6aa6a6ee40202e22460e4e3b4ba2dc46abb6ff4a3db85d5f60c802307` |
| `logs/wirelessregress-wifi.png` | `dc1d814b6edbd5af963e7bd0c7004954c1266b0512f64da04cf24ab88c36a60b` |
| `logs/wirelessregress-bt.png` | `cfb8ed1fd6fdab808958a36570204012a082a513d3f1e501e66ff051b3999470` |
| `logs/231436-run.log` (115200 crackling baseline) | `73ba4941c833d03233c9dca59460a72f0f8e9c10781a175b1a084654ef11474d` |

## Chinese UI

The system-image selection previously kept only English `.lproj` resources.
`sysimage/select-system.py` now keeps `zh-Hans`, `zh-Hant`, `zh_CN` and
`zh_TW`; PingFang trimming also keeps the Medium faces. The focused
`rc.jobs.language` gate opens Language & Region, adds Simplified Chinese and
confirms it. Settings then renders in Chinese, including region and date
format labels, without tofu glyphs.

Evidence: `logs/022305-run.log`, SHA-256
`a6490eb47b0efc3102c8285d60f2c1ec719b8b9c941a61766b23c96ed577d282`.
The final screenshot is `logs/thyme-zh-hans-final.png`, SHA-256
`0f62b092635f95837527778d59c4bb29d0b81fde889599a35b8f5407af5a5d8a`.

The radio teardown near the end of the run is the intentional return to the
loader after `loader_return_after`, not a Wi-Fi failure.

A separate full-system `press_power=90` run blanked the display on the first
short press and woke it on the second. Evidence: `logs/075530-run.log`,
SHA-256 `0d91ebdba4e4615eb7314180d0b288f22515392592eaf73ba9a93d951c61b85d`.

### PM8150L flashlight pulse

A separate bounded `torch=2 torch_secs=2` RAM run identified the PM8150L flash
module on SPMI channel 97, set channel 0 to 125 mA, observed
`INT_RT_STS=0x90` (the LED ramped up), and switched it off after two seconds.
The final readback was `enable=0000 channels=0000 target=0000 (dark)`.

Evidence: `logs/081934-run.log`, SHA-256
`6b6d07900ad0abf4fefc6a8af4bd17b3534f70d9250d5f941d3d475ffed30301`.
This is a hardware-level PASS for the bounded torch path.

The `torch=3` userspace path was then exercised with `torch_test`:

- `AVFlashlight` reported `hasFlashlight YES` and was available;
- mediaserverd opened `/dev/hakios-torch`;
- the flashlight's level request reached the kernel at 1000/1000 and the LED
  turned on;
- the kernel's 30-second safety limit switched it off.

The same `torch_test` process then held one `AVFlashlight` instance across the
full sequence: set level 1, wait five seconds, set level 0, and read the kernel
state. The kernel log records:

```text
torch: 159.648 s: ON (iOS asked for 1000 of 1000; the battery 28 C)
torch: 164.647 s: off (iOS asked for 0)
```

This proves the userspace ON and OFF path used by Control Center.
Evidence: `logs/090116-run.log`, SHA-256
`d8ed668fbf15c9b5408a08347777e7cb278b50599c6b256a24540140927a0631`.

The complete `userland/rc.jobs.torch` scene was then run with
`torch=3 torch_max_s=5`. It exercised both the programmatic path and the stock
Control Center: `AVFlashlight` requested 1000 then 250, the Control Center taps
requested 850, and every request reached the kernel and was bounded by the
configured safety timer. The kernel's summary records:

```text
ON (iOS asked for 1000 of 1000)
ON (iOS asked for 250 of 1000)
ON (iOS asked for 850 of 1000)
ON (iOS asked for 1000 of 1000)
```

Each illumination was followed by the five-second limit and returned dark.
Evidence: `logs/091200-run.log`, SHA-256
`1350d74549e927bb7bc751bf455ea666cf09d6c0d6cfbdf2807d4971605276a7`.

### THYME rear camera identification

The THYME camera driver now reuses the UMI sensor/power implementation with
the official camera service. A `cam=2 cam_after=0` RAM run reached the sensor
and reported:

```text
UMI camera: S5KHMX ID 0x1ad0, revision register 0xa000
UMI camera: module sensor-version source register 0x000e=0x1301
UMI camera: release supply 2 error=0
UMI camera: release supply 1 error=0
UMI camera: release supply 0 error=0
UMI camera: sensor probe finished error=0; sensor stream was not started
```

This proves the THYME GPIO, PMIC, MCLK, CCI and sensor identification/power
sequence. It does not yet prove CSI frames or camera capture.
Evidence: `logs/101242-run.log`, SHA-256
`56994b92e8a30dd9b65f5f9ec13c128189b9849ed1a0d5989e40fe99eddf63e9`.

The same camera stack then ran `cam=6 cam_after=0` with the complete THYME
scene and captured the CSID/IFE test pattern through the DMA path:

```text
UMI CSID TPG: 320x240, stride 400, format 1, bayer 0,
1 frame written whole, the last in place 0
```

The extracted frame is `logs/cam-tpg-0.png`, with raw bytes in
`logs/cam-tpg-0-raw.png`. Evidence:

| File | SHA-256 |
|---|---|
| `logs/104221-run.log` | `9b94e67ba6f84cceaedc934d64293644f56b4e05334a1304fa2778bf069fbdf5` |
| `logs/cam-tpg-0.png` | `a7c9ef8099417362271040cc4c178732df035b1ea7531d39a57c394742aa8a7f` |
| `logs/cam-tpg-0-raw.png` | `59e44ef203036979517327cd2a269c14f6e09881bf76c863e5146015b6984496` |

This is a PASS for the board-level CSID/IFE/DMA capture path, not yet for
frames produced by the S5KHMX sensor.

`cam=3` mode preparation also passed on hardware: 259 initialization writes
and 179 mode-table writes completed, and the sensor read back
`0x034c=0x0bc0`, `0x034e=0x08d0`, `0x0342=0x3ea0`, `0x0340=0x0945`, with
`0x0100=0` (stream still off). All three camera supplies were then released
with error 0. Evidence: `logs/114440-run.log`, SHA-256
`5f700417ba963e44fbb2a4f29c735382ef40d96e1c454494475e3ae9d5ef84cf`.
The complete-scene mode regression is reproducible with
`devices/thyme/camera-mode.sh` (`CAM_MODE=3` by default); the DMA test pattern
uses `devices/thyme/camera-tpg.sh`.

The `cam=4` clock/reset probe also passed from a fresh loader session:

```text
UMI camera: XO-clocked ISP IDs IFE=0x10000001 bus=0x20000000 CSID=0x20000001
UMI camera: ISP inherited masks CSID top=0 RX=0 IFE=0x20000/0/0
UMI camera: CSID480 and IFE-lite48x resets complete; DMA remains disabled
UMI camera: sensor probe finished error=0; sensor stream was not started
```

This validates the THYME Titan-top clock/reset branch and ISP register access,
but not sensor CSI streaming. Evidence: `logs/122824-run.log`, SHA-256
`f5aa54ee6186f2420cb26fcaa7eea930add008daf994abf2a86de419d1784397`.

### Synthetic camera through the iOS stack

The `cam=5 cam_fake=1` scene exercised the userspace path:

- AVFoundation listed a Back Camera with 16 formats and a Front Camera with
  18 formats;
- Camera.app opened the preview;
- mediaserverd's `libhakios.media` received synthetic 1280x720 frames from
  `/dev/hakios-camera`;
- the kernel delivered hundreds of frames while Camera.app was active.

This is a PASS for the AVFoundation/camera-daemon/kernel-device integration
with synthetic frames. It says nothing yet about the physical S5KHMX stream.

| Evidence | SHA-256 |
|---|---|
| `logs/110735-run.log` | `c0d1439ffbc8ea2dc5fbdd550e99d39fc5eb717b0d6aa8589d234bea95ae97f4` |
| `logs/camera-fake-preview.png` | `510455f7d091365e1b986db8de3ad3e67fddfb603904fcdc29b10220a0ba5560` |
| `logs/camera-fake-late.png` | `c2ed0c7f456a1039c7e7f403ce64477d403be5a7031bf75ff1fa2e086c424414` |

### Camera userspace and synthetic-frame path

The `cam=5 cam_fake=1` scene was also run through the complete iOS path:

```text
camera_avtest: 2 video device(s)
  Back Camera ... 16 formats
  Front Camera ... 18 formats
hakios: camera: frames of 1280x720 from the kernel (the Back Camera)
hakios: camera: PrimaryScaler: the first picture given (1504x1128 420f)
```

Camera.app opened the synthetic preview and the kernel delivered hundreds of
1280x720 frames. This is a userspace/AVFoundation/pipeline PASS with synthetic
frames; it is not a real S5KHMX capture.

| Evidence | SHA-256 |
|---|---|
| `logs/110735-run.log` | `c0d1439ffbc8ea2dc5fbdd550e99d39fc5eb717b0d6aa8589d234bea95ae97f4` |
| `logs/camera-fake-preview.png` | `510455f7d091365e1b986db8de3ad3e67fddfb603904fcdc29b10220a0ba5560` |
| `logs/camera-fake-late.png` | `c2ed0c7f456a1039c7e7f403ce64477d403be5a7031bf75ff1fa2e086c424414` |

## Historical verified run

- Loader log: `logs/201710-run.log`, SHA-256
  `e180cfa3ea5ff13a842780c7f1740f5791caf5b98829bdaa04e134781027b8b8`
- Screenshot: `logs/clean-main-wifi.png`, SHA-256
  `220bf17333495c8a3c6c3347aefb01bf486d0303410d84294ae2bd103a574fe3`
- Evidence: Wi-Fi startup gate opened after 9204 ms; `net_test` returned three
  access points in 0.6 s; the stock Wi-Fi Settings page displayed real networks.
- Apple80211 handled 53 power queries and 21 scan requests without a refusal.

Wi-Fi power-cycle gate:

- Loader log: `logs/203537-run.log`, SHA-256
  `075d5f2d3622e27a10d335a61aae3282076cbe9ddbe0c6516c853822ef6a413a`
- Screenshot after power off/on: `logs/wifi-after-toggle.png`, SHA-256
  `16b0cfee4034ce277d65c8412d69f240dccd8ad660f9fd06599f525ef82f6091`
- Both `set 19 (POWER)` requests were accepted. The radio was removed when
  switched off, restarted in 0.1 s when switched on, and scanned networks again.

The historical clean-main run proves that the committed Wi-Fi path still works after a
fresh boot. If a later run fails, compare the source commit, worktree state,
artifact hashes, boot arguments, and loader log before changing driver code.

## Why an earlier pass can disappear

A passing subsystem is only comparable when the complete input set is the same.
Two later 2026-11-02 runs showed why:

- `logs/204958-run.log` used the full wireless command line and passed Wi-Fi
  discovery, Wi-Fi off/on recovery, and Bluetooth LE report delivery in one
  boot.
- `logs/212033-run.log` used the Bluetooth-only command line
  `... bt=1 touch_lat=1`: it did not contain `wifi=1`. The Wi-Fi firmware files
  were present in the scene image, but the kernel never enumerated or started
  the QCA6390. This was an incomplete test invocation, not a source
  regression.

Use `devices/thyme/ram-regress.sh` for RAM regressions. It refuses a dirty tree
unless `ALLOW_DIRTY=1` is explicit, always uses the full
`devices/thyme/ram.args`, selects the THYME ADB serial, and requires the system
and scenario images by path. `xl` now records twelve-digit SHA-256 identities
for the kernel, scene image, and loader as `kernel_sha=`, `image_sha=`, and
`loader_sha=` in the boot command line, so a later log identifies the bytes the
phone actually received rather than only the current Git checkout.

When several ADB devices are attached, set `XL_ADB_SERIAL` or use
`ram-regress.sh`; otherwise `xl` correctly fails closed instead of choosing one.

## Repeated wireless regression on the pinned inputs

Two separate cold RAM boots used the same kernel (`cb57723fc501`), wireless
scene image (`ba246c0e5b3d`) and THYME loader (`60a0fa9c11c9`). Both passed the
Wi-Fi discovery, Wi-Fi power-cycle and Bluetooth LE gate:

| Run | Source | Log SHA-256 |
|---|---|---|
| `logs/225307-run.log` | `7f475447` | `e7f5763b307a4f8a3cf26534053ec87cfd9f064912671c6ed4d95a3220a26087` |
| `logs/230506-run.log` | `5aaf2e22` | `445a32afd1a1235118c60d5a16f138fbfd16e6002a5c91be75dd7aaff8d04bbb` |

The second run is the current UI reference:

| Evidence | SHA-256 |
|---|---|
| `logs/235513-run.log` | `cd437436d2168acb916ba08f7f343ec24b2601ea70634c27095af13ab0a9e88f` |
| `logs/wirelessregress-wifi.png` | `3be43e133b623d312f15c31f1c249f1c75fd6a6c76d503ec2c7c964ce432f8f7` |
| `logs/wirelessregress-bt.png` | `927a712e9e7f76697d87a752d08909c8ed3ad59e38dec7a7377469cf04e3d12e` |

The Wi-Fi page shows the switch on and real 2.4 GHz and 5 GHz networks. The
Bluetooth page shows the switch on and the discovered `Accessory`. In the
second run, `net_test` returned three APs in 0.6 s, Wi-Fi off removed the
interface, Wi-Fi on restarted the radio, and the following scan again returned
networks. The H4 transport ended with 528 LE reports, `queue=0`,
`queue-err=0`, and `enqueue-errors=0`.

### Bluetooth connection result

The Bluetooth-only pairing scene was then run with the same full boot arguments.
Its log is `logs/234132-run.log`, SHA-256
`7de27ab44c9c97c974da427bee19c6ab094b445151267a09be3d8a47298de3ff`,
and the failure screenshot is `logs/wirelessregress-bt.png`.

The HCI trace corrects an earlier interpretation that no connection-complete
event arrived:

```text
iOS opcode=0x2011                 Add Device To White List
iOS opcode=0x200d                 LE Create Connection, filter policy 1
command status 0x200d status=0
LE Enhanced Connection Complete status=0 handle=1 role=0
iOS opcode=0x41d                  LE Read Remote Features
disconnection complete reason=0x3e
```

The link-layer connection is established, then the peer or its connection
setup times out before remote feature exchange. Reason `0x3e` is
`Connection Failed to be Established`. This is not an H4 queue, event-mask or
Connection Complete delivery failure.

The follow-up run `logs/002232-run.log`, SHA-256
`fcc8887b272125a70ad24879933ed1af9397c240841dae97461c1fb4656e2606`,
identifies the peer's advertising report before the attempt:

```text
LE advertising report type=0 (connectable undirected)
RSSI=-99..-105 dBm
LE Enhanced Connection Complete status=0
disconnection complete reason=0x3e
```

The advertiser is connectable, but it is at the edge of usable range. The
controller establishes the link and then loses it before remote feature
exchange. Pairing must next be repeated with a known-good BLE peripheral close
to the phone; this anonymous, approximately -100 dBm peer is not suitable
evidence that the HakiOS host stack cannot pair.

| Pairing evidence | SHA-256 |
|---|---|
| `logs/btpair-le-progress.png` | `40ee458fb5207a954c447489ffa5cfb28f1907840df75d8e338bdb602f432fd2` |
| `logs/btpair-le-result.png` | `0e263981b3ae2db81e0dfd381ac47d894c3bb9c289f1e0a59388d6052d7dd990` |

The delayed retry in `logs/004734-run.log` (SHA-256
`8c5e4b11bd81c2c2c7554d34bd9742b1160168b0ec581cf669f7e09b9ebcc280`)
made two real connection attempts to the same peer and reproduced
`status=0` followed by reason `0x3e` both times. Parsing the advertisements
found stronger connectable advertisers, but the strongest unnamed one was
-84 dBm and the named candidates were still -97/-98 dBm. Stock Settings
continued to select the approximately -100 dBm anonymous peer. A known,
close-range BLE peer is therefore still required before this gate can pass.

## Current-baseline Wi-Fi network gate

The current THYME Wi-Fi driver does not implement the legacy generic driver's
`wifi_join=1`. `net_test joinfile` now reads a gitignored two-line credential
file and issues the same Apple80211 `ASSOCIATE` request Settings uses. It retries
transient joins. This tests the live driver without exposing credentials in the
boot command line or log.

The successful run used kernel `a443cbbdb18a`, scene image
`69dfabccb130`, and loader `60a0fa9c11c9`:

| Evidence | SHA-256 |
|---|---|
| `logs/022344-run.log` | `fad384f09a7810064df64baff463cfc767ae05595d80c4717d0f42bf0bd77942` |
| `logs/wifisafari-example.png` | `9af0847b3e87c52454650144d3aabcd9b85bdb24b31bb945100cab5e75917178` |
| `logs/wifisafari-success.png` | `6731631914a9ab1879de3cc9c5e1dca4d2454deef82883bfe5eeb567e9724da2` |

Observed on hardware:

- Authentication and association succeeded on 5 GHz;
- all four handshake messages completed and pairwise/group keys were installed;
- DHCP assigned `192.168.0.105`, router `192.168.0.1`, and DNS
  `192.168.1.1`, `192.168.0.1`;
- DNS queries and replies reached both servers;
- MobileSafari/WebKit/trustd established TLS connections through en0;
- Safari rendered the HTTPS Apple success page.

`net_test`'s direct `getaddrinfo` call still reports a 30-second failure while
mDNSResponder and Safari resolve the same names later in the same boot. This is
tracked as a test-harness problem, not a network PASS failure.

### Combined wireless regression

The complete cold-boot gate used `userland/rc.jobs.wirelessfull` with the same
full Wi-Fi/Bluetooth argument set. It first joined the private network, obtained
DHCP settings, and opened Apple's HTTPS success page. It then switched Wi-Fi
power off and on, associated again, and finally opened Bluetooth Settings. The
current `0c7b589e` rerun passes every Wi-Fi stage and again populates the
Bluetooth device list.

| Evidence | SHA-256 |
|---|---|
| `logs/023242-run.log` | `35d6f1e395ebc0767d9795c8037139abed520f88bdb6e88634b027eec150eb6b` |
| `logs/wirelessfull-safari.png` | `299c9cef2bdd3fd3c772fcb33ef35599ce242bba64eef3e89248378ac5bd2c51` |
| `logs/wirelessfull-bt.png` | `9e1afc0577ca80ee114241b8eb31555715959dff67b5a974b6af1d3195881c6d` |

Observed:

- initial 5 GHz association, four-way handshake and DHCP succeeded;
- Safari rendered the Apple HTTPS success page;
- Wi-Fi power off removed the interface and power on restarted the radio;
- the second join reached `THE NETWORK IS JOINED` with the pairwise/group keys
  installed;
- Bluetooth Settings listed both `Accessory` and `HONOR X10 Max`;
- the Wi-Fi status icon remained active in the final Bluetooth screenshot.

A current `0c7b589e` rerun (`logs/162111-run.log`) repeated both Wi-Fi joins,
the power cycle and Bluetooth discovery. Its final counters were 157 ordinary
advertisements, 136 scannable advertisements and 69 scan responses, with 65
named advertisements. Settings displayed `LAPTOP-69NFHNVP`. The complete
wireless discovery gate is therefore PASS; pairing remains separate.

A later named-peer attempt, `logs/024316-run.log`, kept Wi-Fi connected but the
list contained only `Accessory` when the second row was tapped. No pairing was
attempted. `HONOR X10 Max` is an intermittent nearby advertisement, not yet a
controlled peer; the known-peer Bluetooth gate remains open.

## THYME UFS survey

The official loader survey was run read-only with `ufs=1` on the full THYME boot
argument set. Survey log `logs/025212-run.log`, SHA-256
`d62c7ecc3c3dc4633085561dd13dd248dff8a730999e173704f0edce25749a87`,
contains the loader result:

```text
ufs: no partition information in this UEFI
```

The loader did execute `ufs_survey`; the failure occurs because the current
Silicium UEFI did not publish any UEFI partition-information handle for the
phone's UFS. There is therefore no BlockIo/GPT path for the survey or for the
kernel's loader-backed block service. The run performed no storage writes.

Before an installer or persistent-storage design can be accepted, the THYME
Silicium UEFI must expose the UFS controller/LUNs and GPT partitions, or an
equivalent read-only native UFS path must be brought up and verified.

The phone's own `xbl_a.img` contains the vendor modules the current image
omits. `tools/uefi-modules.py` identified and extracted, without modifying the
image:

- `UFSDxe` `0d35cd8e-97ea-4f9a-96af-0f0d89f76567`;
- `PartitionDxe` `1fa1f39e-feff-4aae-bd7b-38a070a3b609`;
- `SdccDxe` `f10f76db-42c1-533f-34a8-69be24653110`.

Their PE32 hashes and the next UEFI integration step are recorded in
`docs/uefi-ufs-modules.md`. The vendor binaries remain local and untracked.

The blocker was then removed in the isolated THYME UEFI build. The DXE platform
now carries the phone's own `UFSDxe`, `DiskIoDxe` and `PartitionDxe`, and its BDS
hook performs `EfiBootManagerConnectAll()` before starting the resident loader.
The RAM test `logs/041710-run.log`, SHA-256
`e62b25dc98d0e860087bfba74441422a8042a544670d0c928f87ebdc08d523d5`, enumerated
six LUNs, validated every GPT header/table CRC, and listed the complete
partition set including `super`, `userdata`, both boot slots, `xbl_a/b`,
`tz_a/b`, `modem_a/b` and the loader's partition hashes. This is a read-only
PASS; no write path or installer is accepted by this result.

### UFS-capable full wireless baseline

The same UFS-capable UEFI then passed the complete wireless workload in one RAM
boot. The input set was:

```text
source 25a20d7c
kernel a443cbbdb18a
UEFI   3837561780bf4edd37a7818ba737cd0b91c9a1804d7442eeeff6a2304f8af55d
image  2e074fddf19c1b241e59e552a2b104ef81929356bdf379b1e7248b1961f53e47
scene  373a75aeac33
```

The run enumerated all six UFS LUNs and partitions, then completed:

- Wi-Fi 5 GHz join, four-way handshake and DHCP;
- Safari HTTPS loading;
- Wi-Fi power off/on and a second successful join;
- Bluetooth LE discovery with zero queue errors.

| Evidence | SHA-256 |
|---|---|
| `logs/042810-run.log` | `f024a0b15f061feb49649097f708293bf591f117c81d9bde4a68f8514b137328` |
| `logs/ufs-full-safari.png` | `dfb5ca5eab694969a4bfc8db48b72ae2d4afaceef39e88b48ffbfdab8a0cbad4` |
| `logs/ufs-full-bt.png` | `4667ea92b8a0bac68af0a64c12c661c0887734a6e8cb2569a17631bbdbb4a0a6` |

The final packaged `devices/thyme/prebuilt/xnu-usb.img` was then cold-booted
again with `ufs=1`:

```text
source bf973a76
kernel a443cbbdb18a
UEFI   3837561780bf4edd37a7818ba737cd0b91c9a1804d7442eeeff6a2304f8af55d
loader 7bc139e4b1e4
image 9e219ee5b77b
boot   2d662c991a5abacc9f229d3b9d556665959fbda16ec2887f357b7dea56400e10
```

The log `logs/043951-run.log`, SHA-256
`c1b0b98a05e08ac2c460d08d0c57e4de682b6e8fb4d6477ab7f7ab5372ea8cb9`,
repeated the six-LUN/GPT enumeration and completed the bounded RAM return to
Android.

### Storage layout

The same survey was parsed with `tools/ufs-super.py`. Both liblp metadata slots
validated, and slot A uses 6.25 GB of the 8.50 GB `super`, leaving 2.24 GB
uncovered. `userdata` is about 111.4 GB and ends within 24 KB of LUN 0's end.
There is no free GPT partition. The read-only layout and the persistent-storage
options are recorded in `docs/storage-layout.md`.
