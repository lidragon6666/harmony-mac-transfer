import Foundation
import SwiftUI
import CMtpCore

private struct PhoneEntry: Codable, Identifiable, Hashable {
    let name: String
    let isFolder: Bool
    let size: UInt64
    let handle: UInt32

    var id: UInt32 { handle }
}

private struct DeviceInfoPayload: Codable {
    let manufacturer: String
    let model: String
    let deviceVersion: String
    let storageId: UInt32
    let storageDescription: String
    let capacity: UInt64
    let free: UInt64
}

private struct LocalEntry: Identifiable, Hashable {
    let id: URL
    let name: String
    let isFolder: Bool
    let size: UInt64
}

private final class ProgressBox {
    let update: (UInt64, UInt64) -> Void

    init(update: @escaping (UInt64, UInt64) -> Void) {
        self.update = update
    }
}

private let bridgeProgress: @convention(c)
    (UnsafeMutableRawPointer?, UInt64, UInt64) -> Void = { context, done, total in
        guard let context else { return }
        let box = Unmanaged<ProgressBox>
            .fromOpaque(context)
            .takeUnretainedValue()
        box.update(done, total)
    }

private func bridgeString(_ pointer: UnsafeMutablePointer<CChar>?) -> String? {
    guard let pointer else { return nil }
    let value = String(cString: pointer)
    hm_free_string(pointer)
    return value
}

private func bridgeError(_ pointer: UnsafeMutablePointer<CChar>?) -> String {
    bridgeString(pointer) ?? "Unknown error"
}

private func formatBytes(_ value: UInt64) -> String {
    ByteCountFormatter.string(
        fromByteCount: Int64(min(value, UInt64(Int64.max))),
        countStyle: .file
    )
}

@MainActor
private final class TransferModel: ObservableObject {
    @Published var localURL: URL
    @Published var localEntries: [LocalEntry] = []
    @Published var phoneEntries: [PhoneEntry] = []
    @Published var localSelection: Set<URL> = []
    @Published var phoneSelection: Set<UInt32> = []
    @Published var phonePath = "/"
    @Published var connected = false
    @Published var deviceModel = ""
    @Published var storageFree: UInt64 = 0
    @Published var storageCapacity: UInt64 = 0
    @Published var isBusy = false
    @Published var progress: Double?
    @Published var progressName = ""
    @Published var errorMessage: String?
    @Published var statusMessage = ""
    @Published var showDeleteConfirmation = false
    @Published var showNewFolderPrompt = false
    @Published var newFolderName = ""

    private let queue = DispatchQueue(label: "com.lidragon6666.harmonytransfer.mtp")
    private var session: OpaquePointer?
    private var pollTimer: Timer?
    private var suppressAutoConnect = false
    private var autoConnectFailures = 0

    init() {
        localURL = FileManager.default.urls(
            for: .downloadsDirectory,
            in: .userDomainMask
        ).first ?? FileManager.default.homeDirectoryForCurrentUser
        refreshLocal()
        startPolling()
    }

    // Poll for a plugged-in phone only while the app is open. When one
    // appears (USB "Transfer files" mode), connect automatically.
    private func startPolling() {
        pollTimer = Timer.scheduledTimer(withTimeInterval: 2.0, repeats: true) { [weak self] _ in
            Task { @MainActor in
                self?.pollForPhone()
            }
        }
    }

    private func pollForPhone() {
        guard !connected, !isBusy else { return }
        queue.async { [weak self] in
            let present = hm_detect() == 1
            DispatchQueue.main.async {
                guard let self, !self.connected, !self.isBusy else { return }
                if !present {
                    self.suppressAutoConnect = false
                    self.autoConnectFailures = 0
                    return
                }
                if !self.suppressAutoConnect {
                    self.connect(auto: true)
                }
            }
        }
    }

    // macOS ptpcamerad claims the PTP interface and makes MTP writes time
    // out. Boot it out of the user launchd domain and kill it before
    // connecting; auto-launch returns after reboot. No admin rights needed.
    private nonisolated static func clearPtpcamerad() {
        let uid = getuid()
        for (path, args) in [
            ("/bin/launchctl", ["bootout", "gui/\(uid)/com.apple.ptpcamerad"]),
            ("/usr/bin/pkill", ["-9", "ptpcamerad"])
        ] {
            let process = Process()
            process.executableURL = URL(fileURLWithPath: path)
            process.arguments = args
            process.standardOutput = FileHandle.nullDevice
            process.standardError = FileHandle.nullDevice
            try? process.run()
            process.waitUntilExit()
        }
    }

    var localPathLabel: String {
        localURL.path.replacingOccurrences(
            of: FileManager.default.homeDirectoryForCurrentUser.path,
            with: "~"
        )
    }

    var canGoUpLocally: Bool {
        localURL.path != FileManager.default.homeDirectoryForCurrentUser.path
    }

    func refreshLocal() {
        do {
            let urls = try FileManager.default.contentsOfDirectory(
                at: localURL,
                includingPropertiesForKeys: [
                    .isDirectoryKey,
                    .fileSizeKey
                ],
                options: [.skipsHiddenFiles]
            )

            localEntries = urls.compactMap { url in
                let values = try? url.resourceValues(
                    forKeys: [.isDirectoryKey, .fileSizeKey]
                )
                return LocalEntry(
                    id: url,
                    name: url.lastPathComponent,
                    isFolder: values?.isDirectory ?? false,
                    size: UInt64(values?.fileSize ?? 0)
                )
            }
            .sorted {
                if $0.isFolder != $1.isFolder {
                    return $0.isFolder && !$1.isFolder
                }
                return $0.name.localizedStandardCompare($1.name) == .orderedAscending
            }

            localSelection.removeAll()
        } catch {
            localEntries = []
            errorMessage = error.localizedDescription
        }
    }

    func enterLocal(_ entry: LocalEntry) {
        guard entry.isFolder else { return }
        localURL = entry.id
        refreshLocal()
    }

    func goUpLocal() {
        guard canGoUpLocally else { return }
        localURL = localURL.deletingLastPathComponent()
        refreshLocal()
    }

    func connect(auto: Bool = false) {
        guard !isBusy, !connected else { return }

        isBusy = true
        statusMessage = auto ? "Phone detected, connecting…" : "Connecting…"
        queue.async { [weak self] in
            Self.clearPtpcamerad()
            var errorPointer: UnsafeMutablePointer<CChar>?
            var session = hm_connect(&errorPointer)
            if session == nil {
                // ptpcamerad may have respawned or the endpoint was halted;
                // clear again and retry once.
                if let errorPointer { hm_free_string(errorPointer) }
                errorPointer = nil
                Self.clearPtpcamerad()
                session = hm_connect(&errorPointer)
            }
            guard let session else {
                let message = bridgeError(errorPointer)
                DispatchQueue.main.async {
                    guard let self else { return }
                    self.isBusy = false
                    self.statusMessage = ""
                    if auto {
                        self.autoConnectFailures += 1
                        if self.autoConnectFailures >= 3 {
                            // Stop hammering; wait for replug or manual connect.
                            self.suppressAutoConnect = true
                            self.statusMessage =
                                "Auto-connect failed. Unlock the phone, choose “Transfer files”, then click Connect."
                        }
                    } else {
                        self.errorMessage = message
                    }
                }
                return
            }

            var infoError: UnsafeMutablePointer<CChar>?
            var listError: UnsafeMutablePointer<CChar>?

            let infoJSON = hm_device_info_json(session, &infoError)
            let listJSON = "/".withCString {
                hm_list_json(session, $0, &listError)
            }

            let infoData = infoJSON.flatMap {
                Data(bytes: $0, count: strlen($0))
            }
            let listData = listJSON.flatMap {
                Data(bytes: $0, count: strlen($0))
            }

            let info = infoData.flatMap {
                try? JSONDecoder().decode(DeviceInfoPayload.self, from: $0)
            }
            let entries = listData.flatMap {
                try? JSONDecoder().decode([PhoneEntry].self, from: $0)
            }

            if let infoJSON {
                hm_free_string(infoJSON)
            }
            if let listJSON {
                hm_free_string(listJSON)
            }

            if info == nil || entries == nil {
                let message = bridgeError(infoError ?? listError)
                hm_disconnect(session)
                DispatchQueue.main.async {
                    self?.isBusy = false
                    self?.errorMessage = message
                }
                return
            }

            DispatchQueue.main.async {
                guard let self else { return }
                self.session = session
                self.connected = true
                self.deviceModel = info?.model ?? "Phone"
                self.storageFree = info?.free ?? 0
                self.storageCapacity = info?.capacity ?? 0
                self.phonePath = "/"
                self.phoneEntries = entries ?? []
                self.phoneSelection.removeAll()
                self.isBusy = false
                self.statusMessage = ""
                self.autoConnectFailures = 0
            }
        }
    }

    func disconnect() {
        guard !isBusy else { return }
        guard let session else { return }

        self.session = nil
        connected = false
        // Manual disconnect: do not auto-reconnect until the phone is replugged.
        suppressAutoConnect = true
        statusMessage = ""
        phoneEntries = []
        phoneSelection.removeAll()
        queue.async {
            hm_disconnect(session)
        }
    }

    func refreshPhone() {
        guard !isBusy, let session else { return }
        let path = phonePath

        isBusy = true
        queue.async { [weak self] in
            var errorPointer: UnsafeMutablePointer<CChar>?
            let json = path.withCString {
                hm_list_json(session, $0, &errorPointer)
            }

            guard let json else {
                let message = bridgeError(errorPointer)
                DispatchQueue.main.async {
                    self?.isBusy = false
                    self?.errorMessage = message
                }
                return
            }

            let data = Data(bytes: json, count: strlen(json))
            hm_free_string(json)

            do {
                let entries = try JSONDecoder().decode([PhoneEntry].self, from: data)
                DispatchQueue.main.async {
                    self?.phoneEntries = entries
                    self?.phoneSelection.removeAll()
                    self?.isBusy = false
                }
            } catch {
                DispatchQueue.main.async {
                    self?.isBusy = false
                    self?.errorMessage = error.localizedDescription
                }
            }
        }
    }

    func enterPhone(_ entry: PhoneEntry) {
        guard entry.isFolder else { return }
        phonePath = phonePath == "/" ? "/\(entry.name)" : "\(phonePath)/\(entry.name)"
        refreshPhone()
    }

    func goUpPhone() {
        guard phonePath != "/" else { return }
        let parent = phonePath
            .split(separator: "/")
            .dropLast()
            .joined(separator: "/")
        phonePath = parent.isEmpty ? "/" : "/\(parent)"
        refreshPhone()
    }

    func uploadSelected() {
        guard !isBusy, let session, !localSelection.isEmpty else { return }

        let files = localSelection
            .compactMap { url in
                localEntries.first(where: { $0.id == url })
            }
            .filter { !$0.isFolder }
            .map(\.id)

        guard !files.isEmpty else { return }

        let destination = phonePath
        isBusy = true
        queue.async { [weak self] in
            for file in files {
                let box = ProgressBox { done, total in
                    DispatchQueue.main.async {
                        self?.progressName = file.lastPathComponent
                        self?.progress = total == 0 ? nil : Double(done) / Double(total)
                    }
                }

                var errorPointer: UnsafeMutablePointer<CChar>?
                let result = file.path.withCString { localPath in
                    destination.withCString { remotePath in
                        hm_upload(
                            session,
                            localPath,
                            remotePath,
                            bridgeProgress,
                            Unmanaged.passUnretained(box).toOpaque(),
                            &errorPointer
                        )
                    }
                }

                if result != 0 {
                    let message = bridgeError(errorPointer)
                    DispatchQueue.main.async {
                        self?.isBusy = false
                        self?.progress = nil
                        self?.errorMessage = message
                    }
                    return
                }
            }

            DispatchQueue.main.async {
                self?.isBusy = false
                self?.progress = nil
                self?.progressName = ""
                self?.refreshPhone()
            }
        }
    }

    func downloadSelected() {
        guard !isBusy, let session, !phoneSelection.isEmpty else { return }

        let files = phoneEntries
            .filter { phoneSelection.contains($0.handle) && !$0.isFolder }

        guard !files.isEmpty else { return }

        let destination = localURL
        let currentPhonePath = phonePath
        isBusy = true
        queue.async { [weak self] in
            for file in files {
                let remotePath = currentPhonePath == "/"
                    ? "/\(file.name)"
                    : "\(currentPhonePath)/\(file.name)"
                let localPath = destination
                    .appendingPathComponent(file.name)
                    .path

                let box = ProgressBox { done, total in
                    DispatchQueue.main.async {
                        self?.progressName = file.name
                        self?.progress = total == 0 ? nil : Double(done) / Double(total)
                    }
                }

                var errorPointer: UnsafeMutablePointer<CChar>?
                let result = remotePath.withCString { remote in
                    localPath.withCString { local in
                        hm_download(
                            session,
                            remote,
                            local,
                            bridgeProgress,
                            Unmanaged.passUnretained(box).toOpaque(),
                            &errorPointer
                        )
                    }
                }

                if result != 0 {
                    let message = bridgeError(errorPointer)
                    DispatchQueue.main.async {
                        self?.isBusy = false
                        self?.progress = nil
                        self?.errorMessage = message
                    }
                    return
                }
            }

            DispatchQueue.main.async {
                self?.isBusy = false
                self?.progress = nil
                self?.progressName = ""
                self?.refreshLocal()
            }
        }
    }

    func createFolder() {
        guard !isBusy, let session else { return }
        let name = newFolderName.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !name.isEmpty else { return }

        let path = phonePath == "/" ? "/\(name)" : "\(phonePath)/\(name)"
        newFolderName = ""
        isBusy = true

        queue.async { [weak self] in
            var errorPointer: UnsafeMutablePointer<CChar>?
            let result = path.withCString {
                hm_mkdir(session, $0, &errorPointer)
            }

            DispatchQueue.main.async {
                guard let self else { return }
                self.isBusy = false
                if result != 0 {
                    self.errorMessage = bridgeError(errorPointer)
                } else {
                    self.refreshPhone()
                }
            }
        }
    }

    func deleteSelected() {
        guard !isBusy, let session, !phoneSelection.isEmpty else { return }

        let entries = phoneEntries.filter {
            phoneSelection.contains($0.handle)
        }
        let currentPhonePath = phonePath
        isBusy = true

        queue.async { [weak self] in
            for entry in entries {
                let path = currentPhonePath == "/"
                    ? "/\(entry.name)"
                    : "\(currentPhonePath)/\(entry.name)"

                var errorPointer: UnsafeMutablePointer<CChar>?
                let result = path.withCString {
                    hm_delete(session, $0, &errorPointer)
                }

                if result != 0 {
                    let message = bridgeError(errorPointer)
                    DispatchQueue.main.async {
                        self?.isBusy = false
                        self?.errorMessage = message
                    }
                    return
                }
            }

            DispatchQueue.main.async {
                self?.isBusy = false
                self?.phoneSelection.removeAll()
                self?.refreshPhone()
            }
        }
    }
}

struct ContentView: View {
    @StateObject private var model = TransferModel()

    var body: some View {
        VStack(spacing: 0) {
            toolbar
            Divider()

            HStack(spacing: 0) {
                localPane
                Divider()
                phonePane
            }

            Divider()
            statusBar
        }
        .alert(
            "Error",
            isPresented: Binding(
                get: { model.errorMessage != nil },
                set: { if !$0 { model.errorMessage = nil } }
            )
        ) {
            Button("OK") {
                model.errorMessage = nil
            }
        } message: {
            Text(model.errorMessage ?? "")
        }
        .alert("New Folder", isPresented: $model.showNewFolderPrompt) {
            TextField("Folder name", text: $model.newFolderName)
            Button("Cancel", role: .cancel) {}
            Button("Create") {
                model.createFolder()
            }
        }
        .confirmationDialog(
            "Delete selected items?",
            isPresented: $model.showDeleteConfirmation,
            titleVisibility: .visible
        ) {
            Button("Delete", role: .destructive) {
                model.deleteSelected()
            }
            Button("Cancel", role: .cancel) {}
        }
    }

    private var toolbar: some View {
        HStack(spacing: 10) {
            Button(model.connected ? "Disconnect" : "Connect") {
                if model.connected {
                    model.disconnect()
                } else {
                    model.connect()
                }
            }
            .disabled(model.isBusy)

            Button("Refresh") {
                model.refreshLocal()
                if model.connected {
                    model.refreshPhone()
                }
            }
            .disabled(model.isBusy)

            Divider()
                .frame(height: 20)

            Button("Upload") {
                model.uploadSelected()
            }
            .disabled(
                model.isBusy ||
                !model.connected ||
                model.localSelection.isEmpty
            )

            Button("Download") {
                model.downloadSelected()
            }
            .disabled(
                model.isBusy ||
                !model.connected ||
                model.phoneSelection.isEmpty
            )

            Button("New Folder") {
                model.showNewFolderPrompt = true
            }
            .disabled(model.isBusy || !model.connected)

            Button("Delete") {
                model.showDeleteConfirmation = true
            }
            .disabled(
                model.isBusy ||
                !model.connected ||
                model.phoneSelection.isEmpty
            )

            Spacer()

            if model.isBusy {
                ProgressView()
                    .controlSize(.small)
            }
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 8)
    }

    private var localPane: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text("Mac")
                    .font(.headline)

                Spacer()

                Button {
                    model.goUpLocal()
                } label: {
                    Image(systemName: "arrow.up")
                }
                .buttonStyle(.borderless)
                .disabled(!model.canGoUpLocally)
            }

            Text(model.localPathLabel)
                .font(.caption)
                .foregroundStyle(.secondary)
                .lineLimit(1)

            List(selection: $model.localSelection) {
                ForEach(model.localEntries) { entry in
                    HStack(spacing: 8) {
                        Image(systemName: entry.isFolder ? "folder.fill" : "doc")
                            .foregroundStyle(entry.isFolder ? .yellow : .secondary)
                            .frame(width: 20)

                        Text(entry.name)
                            .lineLimit(1)

                        Spacer()

                        if !entry.isFolder {
                            Text(formatBytes(entry.size))
                                .foregroundStyle(.secondary)
                                .font(.caption)
                        }
                    }
                    .contentShape(Rectangle())
                    .tag(entry.id)
                    .onTapGesture(count: 2) {
                        model.enterLocal(entry)
                    }
                }
            }
            .listStyle(.inset)
        }
        .padding(12)
        .frame(maxWidth: .infinity, maxHeight: .infinity)
    }

    private var phonePane: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text("Phone")
                    .font(.headline)

                Spacer()

                Button {
                    model.goUpPhone()
                } label: {
                    Image(systemName: "arrow.up")
                }
                .buttonStyle(.borderless)
                .disabled(!model.connected || model.phonePath == "/")
            }

            if model.connected {
                Text(model.phonePath)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .lineLimit(1)

                List(selection: $model.phoneSelection) {
                    ForEach(model.phoneEntries) { entry in
                        HStack(spacing: 8) {
                            Image(systemName: entry.isFolder ? "folder.fill" : "doc")
                                .foregroundStyle(entry.isFolder ? .yellow : .secondary)
                                .frame(width: 20)

                            Text(entry.name)
                                .lineLimit(1)

                            Spacer()

                            if !entry.isFolder {
                                Text(formatBytes(entry.size))
                                    .foregroundStyle(.secondary)
                                    .font(.caption)
                            }
                        }
                        .contentShape(Rectangle())
                        .tag(entry.handle)
                        .onTapGesture(count: 2) {
                            model.enterPhone(entry)
                        }
                    }
                }
                .listStyle(.inset)
            } else {
                Spacer()

                VStack(spacing: 12) {
                    Image(systemName: "iphone")
                        .font(.system(size: 42))
                        .foregroundStyle(.secondary)

                    Text("Connect phone")
                        .font(.title3)
                        .fontWeight(.semibold)

                    Text("Unlock the phone and choose “Transfer files”\nwhen the USB notification appears.")
                        .multilineTextAlignment(.center)
                        .foregroundStyle(.secondary)

                    Button("Connect") {
                        model.connect()
                    }
                }
                .frame(maxWidth: .infinity)

                Spacer()
            }
        }
        .padding(12)
        .frame(maxWidth: .infinity, maxHeight: .infinity)
    }

    private var statusBar: some View {
        HStack(spacing: 10) {
            if model.connected {
                Text(model.deviceModel)
                    .fontWeight(.medium)

                Text(
                    "\(formatBytes(model.storageFree)) free of " +
                    "\(formatBytes(model.storageCapacity))"
                )
                .foregroundStyle(.secondary)
            } else {
                Text(model.statusMessage.isEmpty
                     ? "Waiting for phone… plug in and choose “Transfer files”"
                     : model.statusMessage)
                    .foregroundStyle(.secondary)
            }

            Spacer()

            if let progress = model.progress {
                Text(model.progressName)
                    .lineLimit(1)
                    .frame(maxWidth: 180, alignment: .trailing)

                ProgressView(value: progress)
                    .frame(width: 150)

                Text("\(Int(progress * 100))%")
                    .monospacedDigit()
                    .frame(width: 42, alignment: .trailing)
            }
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 8)
    }
}
