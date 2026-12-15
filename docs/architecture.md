# Architecture

## Overview

```
┌────────────────────────────┐   ┌──────────────┐
│ HarmonyTransfer.app        │   │ hmmtp (CLI)  │
│ SwiftUI dual-pane GUI      │   │ src/main.cpp │
└─────────────┬──────────────┘   └──────┬───────┘
              │ C bridge                │
        src/include/bridge.h            │
        src/bridge.cpp                  │
              └───────────┬─────────────┘
                  ┌───────▼────────┐
                  │ MTP core       │  src/mtp.h / mtp.cpp
                  │ (transport-    │  PTP/MTP containers, datasets,
                  │  agnostic)     │  sessions, streaming transfers
                  └───────┬────────┘
                  ┌───────▼────────┐
                  │ Transport      │  hm::Transport interface
                  ├────────────────┤
                  │ libusb bulk    │  src/usb_transport.cpp (macOS)
                  │ mock device    │  tests/mock_test.cpp
                  └────────────────┘
```

The phone side is the HarmonyOS system MTP server, exposed over USB in
**Transfer files** mode. No phone app, no developer mode.

## Why MTP

macOS has no MTP support, which is why HarmonyOS/Android phones don't
show up in Finder. The alternatives were evaluated in
[feasibility-report.md](feasibility-report.md): a phone-side app
(rejected — the goal is Mac-only software, MacDroid-style), and `hdc`
(HarmonyOS debug bridge; powerful, incl. wireless and gallery export,
but needs developer mode and its binary redistribution terms are
unclear). MTP needs nothing on the phone beyond picking a USB mode.

## Real-device quirks (Mate 90 Pro, HarmonyOS 7.0.0.115)

These cost real debugging time; they are baked into the code and noted
here so they don't regress:

1. **Product string says "HDC Device"** even though the single exposed
   interface is standard MTP (class 06/01/01, named `MTP`). Don't
   filter devices by product name.
2. **Bulk reads are packet-based.** The phone sends a whole MTP
   container in one bulk packet; asking libusb for only the 12-byte
   header loses the rest. The transport reads 64 KiB packets into a
   buffer and serves exact-size reads from it.
3. **macOS `ptpcamerad` claims the PTP interface**, leaving the bulk
   OUT endpoint halted; the first write NAKs until timeout. Mitigations:
   clear halt on both endpoints after claiming, retry writes after
   clearing halt, and (GUI) boot out + kill `ptpcamerad` before
   connecting.
4. **Sessions survive USB re-claims.** If `CloseSession` never landed,
   the next `OpenSession` returns `SessionAlreadyOpened (0x201E)` —
   treated as success.
5. **`CloseSession` gets no response.** Waiting for it hangs the CLI;
   it is sent best-effort.
6. **Gallery is visible in Transfer files mode** on this device
   (`DCIM` and the gallery folder both list), contrary to some Huawei
   documentation for other models.

## GUI notes

- SwiftUI app, macOS 14+, built with SwiftPM (`Package.swift` at repo
  root; the C++ core is the `CMtpCore` target).
- All MTP work runs on a serial background queue; the C bridge returns
  JSON for listings/device info and reports progress via callback.
- Auto-detect polls `hm_detect()` every 2 seconds **only while the app
  is open**. Manual disconnect suppresses auto-reconnect until the
  phone is replugged; three failed auto-connects also suppress it.
- `build-app.sh` assembles `HarmonyTransfer.app`, bundles libusb
  (install name rewritten to `@executable_path/../Frameworks/...`),
  generates `AppIcon.icns` from `assets/icon.jpg.b64`, and ad-hoc
  signs. The icon source is stored base64 because repository pushes
  here are UTF-8-only.

## Testing

`tests/mock_test.cpp` implements an in-memory MTP device (including
7-byte partial reads, Chinese filenames, nested folders) and covers
device info, storages, list, path resolution, upload/download content
equality, mkdir, delete, and progress callbacks. It cannot reproduce
USB packet semantics or `ptpcamerad` — those need real hardware.
