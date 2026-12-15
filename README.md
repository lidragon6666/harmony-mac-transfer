# harmony-mac-transfer

Transfer files between a HarmonyOS phone and a Mac — **Mac-side software
only, no phone app**, in the spirit of MacDroid.

macOS has no MTP support. HarmonyOS phones expose a system MTP server over
USB when you pick the **Transfer files** USB mode. This project is a C++17
MTP client core with two front ends:

- **HarmonyTransfer.app** — native SwiftUI dual-pane file manager
  (Mac files | phone files) with auto-detect and auto-connect.
- **`hmmtp`** — command-line tool for scripting and diagnostics.

> 中文简介：鸿蒙手机与 Mac 之间的文件互传工具。只装 Mac 软件、手机不装
> 任何应用，插线选「传输文件」即可。图形界面会自动识别手机并连接，
> 也提供命令行工具 `hmmtp`。

## Features

- Browse phone storage incl. `DCIM` and the gallery folder; Chinese
  filenames fully supported
- Upload / download (multi-select, progress bar), create folders, delete
- Files larger than 4 GiB, streaming transfers with cancel support
- Auto-detect: the app polls for the phone while it is open and connects
  automatically; no terminal commands needed
- Works around macOS `ptpcamerad` claiming the PTP interface
  (the app clears it before connecting; see Troubleshooting for the CLI)
- Mock-device test suite — protocol tests run without a phone

## Verified hardware

- Huawei Mate 90 Pro (CMS-AL20, HarmonyOS 7.0.0.115) + Apple Silicon Mac,
  2026-12-15: device info, storages, listing, upload/download/delete
  round-trip all verified on real hardware.

## Install the app (build from source)

Requirements: macOS 14+, Xcode Command Line Tools, Homebrew.

```sh
brew install libusb
git clone https://github.com/lidragon6666/harmony-mac-transfer.git
cd harmony-mac-transfer
bash build-app.sh
cp -R build/HarmonyTransfer.app /Applications/
open /Applications/HarmonyTransfer.app
```

The app bundle includes libusb and is ad-hoc signed. On your own Mac it
opens directly; if you share it, the recipient may need right-click →
Open once (Gatekeeper), since it is not notarized.

## Use

1. Open HarmonyTransfer.
2. Connect the phone with a data cable (USB 3 cable for full speed; the
   bundled cable may be USB 2.0 only), unlock it, and choose USB mode
   **Transfer files**.
3. The app detects the phone and connects automatically. Browse both
   panes, select files, and use Upload / Download in the toolbar.
   Double-click a folder to enter it.

## CLI (`hmmtp`)

```sh
brew install libusb cmake pkg-config
cmake -S . -B build
cmake --build build
./build/mock_test        # protocol tests, no phone needed

./build/hmmtp detect
./build/hmmtp info
./build/hmmtp storages
./build/hmmtp ls /
./build/hmmtp ls /Download
./build/hmmtp get /Download/report.pdf ~/Downloads/report.pdf
./build/hmmtp put ~/Desktop/movie.mp4 /Download
./build/hmmtp mkdir /Download/backup
./build/hmmtp rm /Download/old.zip
./build/hmmtp usb-dump   # diagnostics: list USB interfaces
```

Set `HMTP_DEBUG=1` to trace MTP transactions on stderr.

## Troubleshooting

**First write times out / `LIBUSB_ERROR_TIMEOUT` (CLI)**
macOS `ptpcamerad` (Photos/Image Capture daemon) claims the PTP
interface. Clear it, replug the phone, and retry:

```sh
launchctl bootout gui/$(id -u)/com.apple.ptpcamerad
pkill -9 ptpcamerad
```

Auto-launch returns after reboot. The GUI app does this automatically.

**Phone not detected**
Unlock the phone and make sure USB mode is **Transfer files** (not
charging only). Try another cable/port; some cables are charge-only.
`./build/hmmtp usb-dump` should show a `12d1:xxxx` device with an
interface named `MTP` (class 06/01/01).

**Session errors after a crashed run**
HarmonyOS may keep the MTP session open; the client treats
`SessionAlreadyOpened` as success, so just run it again.

## Project layout

```
src/mtp.h / mtp.cpp        MTP protocol core (transport-agnostic)
src/usb_transport.cpp      libusb bulk transport
src/include/bridge.h       C bridge used by the SwiftUI app
src/bridge.cpp             bridge implementation (JSON results)
src/main.cpp               hmmtp CLI
app/                       SwiftUI app (HarmonyTransfer)
tests/mock_test.cpp        mock MTP device + protocol tests
docs/feasibility-report.md research notes (Chinese)
docs/architecture.md       design notes
assets/                    app icon source (base64; see build-app.sh)
```

See [docs/architecture.md](docs/architecture.md) for design details and
the real-device quirks baked into the code.

## Roadmap

- [x] MTP core + CLI, verified on Mate 90 Pro
- [x] SwiftUI dual-pane GUI with auto-connect, packaged as .app
- [ ] Drag & drop between panes, transfer queue
- [ ] hdc channel (developer mode): gallery export, wireless
- [ ] Finder mount (FSKit/macFUSE), MacDroid-style
- [ ] Universal binary + notarized releases

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). Bug reports with `hmmtp usb-dump`
output and `HMTP_DEBUG=1` traces are especially helpful.

## License

MIT — see [LICENSE](LICENSE).
