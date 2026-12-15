# harmony-mac-transfer

Transfer files between a HarmonyOS phone (e.g. Huawei Mate 90 Pro, HarmonyOS 7)
and a Mac — **Mac-side software only, no phone app**, in the spirit of MacDroid.

macOS has no MTP support. HarmonyOS phones expose a system MTP server over USB
when you pick the "Transfer files" USB mode. This project is a C++17 MTP client
core plus a CLI (`hmmtp`). A GUI is planned as a later phase.

## Status

- MTP protocol core: device info, storages, list, download, upload, mkdir,
  delete, path resolution, Chinese filenames, >4 GiB files, progress + cancel.
- USB transport via libusb.
- Mock-device test suite (no phone needed).
- **Verified on real hardware** (2026-12-15): Huawei Mate 90 Pro
  (CMS-AL20, HarmonyOS 7.0.0.115) on an Apple Silicon Mac. Device info,
  storages, listing (incl. DCIM and the gallery folder, Chinese names),
  upload/download/delete round-trip all work.

## Build (macOS)

```sh
brew install libusb cmake pkg-config
cmake -S . -B build
cmake --build build
./build/mock_test   # sanity check, no phone needed
```

## Use

1. Unlock the phone, connect it to the Mac with a data cable
   (USB 3 cable for full speed; the bundled cable may be USB 2.0 only).
2. On the phone, choose USB mode **Transfer files**. On the Mate 90 Pro
   this exposes everything, including DCIM and the gallery folder.
3. Quit Photos / Image Capture if they grab the device. macOS's
   `ptpcamerad` may also claim the PTP interface and make the first write
   time out; if that happens run:
   `launchctl bootout gui/$(id -u)/com.apple.ptpcamerad; pkill -9 ptpcamerad`
   (auto-launch returns after reboot), replug the phone, and retry.

```sh
./build/hmmtp detect
./build/hmmtp info
./build/hmmtp ls /
./build/hmmtp ls /Download
./build/hmmtp get /Download/report.pdf ~/Downloads/
./build/hmmtp put ~/Desktop/movie.mp4 /Download
./build/hmmtp mkdir /Download/backup
./build/hmmtp rm /Download/old.zip
```

## Roadmap

- [ ] Real-device verification (Mate 90 Pro + Mac): directory layout,
      gallery-mode behavior, throughput, large files.
- [ ] hdc channel (developer mode): gallery export via mediatool, wireless.
- [ ] GUI: dual-pane file manager (Qt), drag & drop.
- [ ] Finder mount (FSKit/macFUSE), MacDroid-style.

## License

MIT
