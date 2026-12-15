# Contributing

Thanks for your interest! This is a small, focused project: a C++17 MTP
core, a CLI, and a SwiftUI app for HarmonyOS ↔ Mac file transfer.

## Getting started

```sh
brew install libusb cmake pkg-config
cmake -S . -B build && cmake --build build
./build/mock_test          # protocol tests against a mock MTP device
bash build-app.sh          # build HarmonyTransfer.app
```

## Ground rules

- **No phone-side app.** The whole point is using the phone's built-in
  MTP server. Features must work Mac-side only.
- **Protocol changes need mock tests.** If you touch `src/mtp.cpp`,
  extend `tests/mock_test.cpp` so the behavior is covered without
  hardware. Real-device quirks (see `docs/architecture.md`) should be
  reproduced in the mock when possible.
- **Keep the core transport-agnostic.** `src/mtp.*` must not depend on
  libusb or macOS; USB specifics live in `src/usb_transport.cpp`, and
  the SwiftUI app talks only to the C bridge (`src/include/bridge.h`).
- Match the existing style: C++17, `-Wall -Wextra` clean, SwiftUI with
  no external dependencies.

## Reporting bugs

Please include:

- Phone model + HarmonyOS version, Mac model + macOS version
- `./build/hmmtp usb-dump` output (the Huawei `12d1:xxxx` section)
- For connection/transfer failures, an `HMTP_DEBUG=1` trace
- Whether Photos/Image Capture was open, and your USB cable type

## Pull requests

- One topic per PR; describe what you tested (mock tests and, if
  possible, real hardware).
- Update `CHANGELOG.md` under *Unreleased*.
