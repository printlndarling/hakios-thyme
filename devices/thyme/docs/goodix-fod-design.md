# Xiaomi Mi 10S (`thyme`) — Goodix Optical FOD / BiometricKit Design (iOS 16.5)

Date: 2026-12-29
Status: Static audit & architecture design complete; kernel Goodix driver and BiometricKit daemon pending implementation.

---

## 1. iOS 16.5 (`20F66`) Live Audit

- **Already running**:
  - `keybagd` (`/usr/libexec/keybagd -t 15`) with persistent `HKS2` keybag (`/private/var/keybags/systembag.kb`) and PBKDF2-HMAC-SHA256 + RFC 3394 keychain.
  - `coreauthd` (`/System/Library/Frameworks/LocalAuthentication.framework/Support/coreauthd`).
- **Currently excluded / absent in minimal root**:
  - `userland/mkjobs.py:217` excludes `biometrickitd` and `pearld` (plus `thermalmonitord`, `nfcd`, `datamigrator`, `backupd`).
  - `sysimage/` on this host does not currently hold `usr/libexec/biometrickitd` or `BiometricKit*.framework` launch plists; these must be staged from the iOS 16.5 `20F66` IPSW before implementing XPC service overrides.

---

## 2. Hardware Delta vs Reference (`thyme` Goodix vs K90 `mi_fp`/`QBT`)

| Layer | Xiaomi Mi 10S (`thyme`, SM8250-AC) | Reference (`annibale`, SM8750) |
|---|---|---|
| Sensor type | Goodix optical under-display (`goodix,fingerprint`) | Ultrasonic (`mi_fp` + `QBT`) |
| Board GPIOs | `10` / `23` / `24` (surveyed only) | Separate ultrasonic bus |
| Illumination | Requires OLED local HBM spot during capture | No optical spot required |
| Secure TA | Goodix QTEE TA / SPI | Qualcomm QBT TA |
| Existing repo driver | None (`devices/thyme/drivers/input/` has keys/rpmh/touch/touch_boost only) | Separate |

Because the sensor hardware, HAL, and TA are completely different, **no SM8750/iOS 26 register offsets or HAL code can be copied**.

---

## 3. Five-Stage Bring-Up Architecture

1. **Stage 1 — Kernel Goodix Probe (`/dev/hakios-fp`)**:
   - Survey regulators, reset/IRQ GPIOs (`10/23/24`), and SPI bus ownership.
   - Read Goodix chip ID cleanly without panicking; keep behind default-off `fp=1` boot-arg.
   - **Live result (`5ae768af`)**: `kern.hakios.fp_state: enabled=1 pwr=0/0 irq=0/0 rst=0x1/0 pulse_irq=0->0->0` — confirms `pwr(10)` and `irq(23)` read `0/0` RAZ (TZ/XPU-protected); attempting an EL1 write to `GPIO 10` (`fp=2` test, reverted) triggered an immediate fault/reboot back to Android, proving Goodix sensor power-up requires the QTEE TA / TZ path rather than direct EL1 TLMM writes.
2. **Stage 2 — OLED Local HBM + `FTS521` FOD Region Handoff**:
   - Coordinate finger-down events inside the optical sensor zone from `hakios.thyme_touch.c` with DCS local HBM enable/disable in `hakios.thyme_display.c`.
   - Guarantee fail-safe HBM turn-off on finger lift, timeout, or lock/blank.
3. **Stage 3 — iOS 16.5 MobileGestalt & SpringBoard Integration**:
   - Override `HasMesa` / Touch ID capability queries empirically on iOS 16.5 (`20F66`), keeping `Face ID` disabled.
   - Render the optical scan ring overlay at the physical sensor coordinates on lockscreen and enrollment UI.
4. **Stage 4 — Userspace `BiometricKitXPCServer` Daemon**:
   - Replace/provide `com.apple.biometrickitd` serving iOS 16.5 `BiometricKit` XPC selectors (`enroll`, `match`, `cancel`, `removeIdentity`, `identities`).
   - Communicate with `/dev/hakios-fp` (and Goodix QTEE TA once brought up).
5. **Stage 5 — Composite KofN Verification**:
   - Verify all three authorization states on real hardware:
     1. Passcode set, no fingerprint enrolled → passcode-only unlock & settings auth.
     2. Passcode set + fingerprint enrolled → passcode **OR** fingerprint (KofN) unlock & auth.
     3. No passcode set → biometric disabled cleanly without phantom prompts.

---

## 4. No-SEP Software Trust Boundary

> **Security notice**: Xiaomi Mi 10S has no Apple Secure Enclave Processor (SEP).

- Template storage, match decision forwarding, and `coreauthd` / `keybagd` unlock signaling are **AP/QTEE software-trusted**, **not** hardware SEP-isolated.
- The persistent `HKS2` passcode keybag (`/private/var/keybags/systembag.kb`) remains the root cryptographic boundary for device unlock and keychain wrapping.
- Documentation and UI claims must clearly distinguish software-trusted Touch ID integration from Apple's hardware SEP security model.
