# Changelog

All notable changes to this project are documented here.
Format follows [Keep a Changelog](https://keepachangelog.com/);
versioning follows [SemVer](https://semver.org/).

## [Unreleased]

### Added
- Frosted-glass minimalist GUI redesign: aurora gradient backdrop, glass
  panes/pills/capsule progress, animated waiting state.
- SwiftUI dual-pane GUI (`HarmonyTransfer.app`): auto-detect/auto-connect
  while the app is open, multi-select upload/download/delete, progress
  and status bar, app icon, bundled libusb, ad-hoc signing.
- C bridge (`src/include/bridge.h`) over the MTP core for Swift interop,
  including `hm_detect()` for device polling.
- `hmmtp usb-dump` diagnostic command and `HMTP_DEBUG=1` tracing.

### Fixed (real-device findings, Mate 90 Pro)
- USB bulk reads are now packet-buffered (64 KiB); requesting only the
  12-byte container header lost the rest of the packet.
- Halted bulk endpoints are cleared after claiming the interface, and
  writes retry after clearing halt (macOS `ptpcamerad` interference).
- `SessionAlreadyOpened` is treated as a successful `OpenSession`;
  HarmonyOS keeps the session across USB re-claims.
- `CloseSession` is best-effort; HarmonyOS does not answer it and
  waiting hung the CLI on exit.
- Standard PTP/MTP interface is preferred over Huawei vendor-class
  interfaces when selecting the USB interface.

## [0.1.0] - 2026-12-14

### Added
- C++17 MTP client core: device info, storages, list, download, upload,
  mkdir, delete, path resolution, Chinese filenames, >4 GiB files,
  progress + cancel.
- libusb transport and `hmmtp` CLI
  (`detect | info | storages | ls | get | put | mkdir | rm`).
- Mock MTP device test suite.
- Feasibility report (`docs/feasibility-report.md`).
