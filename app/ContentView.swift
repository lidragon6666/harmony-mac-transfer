import AppKit
import Foundation
import SwiftUI
import CMtpCore

private struct WindowGlassBackground: NSViewRepresentable {
    func makeNSView(context: Context) -> NSVisualEffectView {
        let effectView = NSVisualEffectView()
        effectView.material = .underWindowBackground
        effectView.blendingMode = .behindWindow
        effectView.state = .active
        effectView.isEmphasized = false
        return effectView
    }

    func updateNSView(_ nsView: NSVisualEffectView, context: Context) {
        nsView.material = .underWindowBackground
        nsView.blendingMode = .behindWindow
        nsView.state = .active
    }
}

private struct WindowConfigurator: NSViewRepresentable {
    func makeNSView(context: Context) -> NSView {
        WindowConfiguratorView()
    }

    func updateNSView(_ nsView: NSView, context: Context) {}
}

private final class WindowConfiguratorView: NSView {
    override func viewDidMoveToWindow() {
        super.viewDidMoveToWindow()
        guard let window else { return }

        window.isOpaque = false
        window.backgroundColor = .clear
        window.titlebarAppearsTransparent = true
        window.titleVisibility = .hidden
        window.styleMask.insert(.fullSizeContentView)
    }
}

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

private struct GlassSurface: ViewModifier {
    var cornerRadius: CGFloat

    func body(content: Content) -> some View {
        content
            .background(.thinMaterial, in: RoundedRectangle(
                cornerRadius: cornerRadius,
                style: .continuous
            ))
            .overlay {
                RoundedRectangle(cornerRadius: cornerRadius, style: .continuous)
                    .strokeBorder(Color.primary.opacity(0.09), lineWidth: 1)
            }
            .shadow(color: .black.opacity(0.09), radius: 24, x: 0, y: 10)
    }
}

private extension View {
    func glassSurface(cornerRadius: CGFloat = 24) -> some View {
        modifier(GlassSurface(cornerRadius: cornerRadius))
    }
}

private struct GlassIconButton: View {
    let symbol: String
    let title: String
    var prominent = false
    var role: ButtonRole? = nil
    let action: () -> Void

    @State private var isHovering = false

    var body: some View {
        Button(role: role, action: action) {
            Image(systemName: symbol)
                .font(.system(size: 13, weight: .semibold))
                .foregroundStyle(prominent ? Color.white : Color.primary.opacity(0.82))
                .frame(width: 34, height: 34)
                .background {
                    RoundedRectangle(cornerRadius: 11, style: .continuous)
                        .fill(backgroundColor)
                }
                .overlay {
                    RoundedRectangle(cornerRadius: 11, style: .continuous)
                        .strokeBorder(Color.white.opacity(prominent ? 0.16 : 0.42), lineWidth: 1)
                }
                .scaleEffect(isHovering ? 1.045 : 1)
                .animation(.easeOut(duration: 0.16), value: isHovering)
        }
        .buttonStyle(.plain)
        .help(title)
        .onHover { isHovering = $0 }
    }

    private var backgroundColor: Color {
        if prominent {
            return isHovering
                ? Color.accentColor.opacity(0.95)
                : Color.accentColor.opacity(0.82)
        }
        return Color.primary.opacity(isHovering ? 0.105 : 0.055)
    }
}

private struct FileRow: View {
    let name: String
    let isFolder: Bool
    let size: UInt64
    let isSelected: Bool
    let onDoubleClick: () -> Void

    @State private var isHovering = false

    var body: some View {
        HStack(spacing: 12) {
            Image(systemName: isFolder ? "folder.fill" : "doc.fill")
                .font(.system(size: 14, weight: .medium))
                .foregroundStyle(isFolder ? Color.orange : Color.secondary)
                .frame(width: 34, height: 34)
                .background {
                    RoundedRectangle(cornerRadius: 11, style: .continuous)
                        .fill(isFolder
                              ? Color.orange.opacity(0.13)
                              : Color.primary.opacity(0.055))
                }

            Text(name)
                .font(.system(size: 13, weight: isFolder ? .medium : .regular))
                .foregroundStyle(.primary)
                .lineLimit(1)

            Spacer(minLength: 12)

            if !isFolder {
                Text(formatBytes(size))
                    .font(.system(size: 11, weight: .regular, design: .rounded))
                    .monospacedDigit()
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
            }
        }
        .padding(.horizontal, 10)
        .padding(.vertical, 5)
        .contentShape(RoundedRectangle(cornerRadius: 13, style: .continuous))
        .background {
            RoundedRectangle(cornerRadius: 13, style: .continuous)
                .fill(rowColor)
        }
        .overlay {
            RoundedRectangle(cornerRadius: 13, style: .continuous)
                .strokeBorder(
                    isSelected ? Color.accentColor.opacity(0.18) : .clear,
                    lineWidth: 1
                )
        }
        .onHover { isHovering = $0 }
        .onTapGesture(count: 2, perform: onDoubleClick)
        .animation(.easeOut(duration: 0.14), value: isSelected)
        .animation(.easeOut(duration: 0.14), value: isHovering)
    }

    private var rowColor: Color {
        if isSelected {
            return Color.accentColor.opacity(0.14)
        }
        return Color.primary.opacity(isHovering ? 0.055 : 0.001)
    }
}

private struct WaitingPulse: View {
    @State private var isExpanded = false

    var body: some View {
        ZStack {
            Circle()
                .stroke(Color.accentColor.opacity(0.16), lineWidth: 1)
                .frame(width: 90, height: 90)
                .scaleEffect(isExpanded ? 1.3 : 0.82)
                .opacity(isExpanded ? 0 : 0.8)

            Circle()
                .fill(.ultraThinMaterial)
                .frame(width: 70, height: 70)
                .overlay {
                    Image(systemName: "iphone")
                        .font(.system(size: 27, weight: .light))
                        .foregroundStyle(Color.accentColor.opacity(0.8))
                }
                .overlay {
                    Circle().strokeBorder(Color.primary.opacity(0.08), lineWidth: 1)
                }
        }
        .frame(width: 120, height: 120)
        .onAppear {
            withAnimation(.easeOut(duration: 2.2).repeatForever(autoreverses: false)) {
                isExpanded = true
            }
        }
    }
}

struct ContentView: View {
    @StateObject private var model = TransferModel()

    var body: some View {
        ZStack {
            WindowGlassBackground()
                .ignoresSafeArea()

            auroraBackground
                .ignoresSafeArea()
                .allowsHitTesting(false)

            VStack(spacing: 18) {
                header

                HStack(spacing: 14) {
                    localPane
                    phonePane
                }
                .frame(maxWidth: .infinity, maxHeight: .infinity)

                footer
            }
            .padding(22)

            if let progress = model.progress {
                transferCapsule(progress: progress)
                    .frame(maxHeight: .infinity, alignment: .bottom)
                    .padding(.bottom, 18)
                    .transition(.move(edge: .bottom).combined(with: .opacity))
                    .zIndex(2)
            }
        }
        .background {
            WindowConfigurator()
                .allowsHitTesting(false)
        }
        .frame(minWidth: 820, minHeight: 560)
        .animation(.spring(response: 0.42, dampingFraction: 0.88), value: model.connected)
        .animation(.easeInOut(duration: 0.24), value: model.progress != nil)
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

    private var auroraBackground: some View {
        GeometryReader { proxy in
            ZStack {
                Ellipse()
                    .fill(Color.indigo.opacity(0.045))
                    .frame(width: proxy.size.width * 0.74, height: proxy.size.height * 0.66)
                    .blur(radius: 100)
                    .offset(x: -proxy.size.width * 0.27, y: -proxy.size.height * 0.35)

                Ellipse()
                    .fill(Color.purple.opacity(0.035))
                    .frame(width: proxy.size.width * 0.72, height: proxy.size.height * 0.65)
                    .blur(radius: 110)
                    .offset(x: proxy.size.width * 0.34, y: -proxy.size.height * 0.31)

                Ellipse()
                    .fill(Color.teal.opacity(0.035))
                    .frame(width: proxy.size.width * 0.76, height: proxy.size.height * 0.75)
                    .blur(radius: 105)
                    .offset(x: proxy.size.width * 0.08, y: proxy.size.height * 0.43)
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            .clipped()
        }
    }

    private var header: some View {
        HStack(spacing: 16) {
            VStack(alignment: .leading, spacing: 3) {
                Text("HarmonyTransfer")
                    .font(.system(size: 16, weight: .semibold, design: .rounded))
                    .tracking(-0.25)

                Text("Move files between your Mac and phone")
                    .font(.system(size: 11, weight: .regular))
                    .foregroundStyle(.secondary)
            }

            Spacer(minLength: 18)

            connectionPill

            if model.connected {
                storageIndicator
                    .transition(.opacity.combined(with: .move(edge: .trailing)))
            }

            HStack(spacing: 7) {
                GlassIconButton(
                    symbol: model.connected ? "cable.connector.slash" : "cable.connector",
                    title: model.connected ? "Disconnect" : "Connect"
                ) {
                    if model.connected {
                        model.disconnect()
                    } else {
                        model.connect()
                    }
                }
                .disabled(model.isBusy)

                GlassIconButton(symbol: "arrow.clockwise", title: "Refresh") {
                    model.refreshLocal()
                    if model.connected {
                        model.refreshPhone()
                    }
                }
                .disabled(model.isBusy)
            }
        }
        .padding(.horizontal, 17)
        .padding(.vertical, 13)
        .glassSurface(cornerRadius: 21)
    }

    private var connectionPill: some View {
        HStack(spacing: 8) {
            Circle()
                .fill(model.connected ? Color.green : (model.isBusy ? Color.orange : Color.secondary.opacity(0.65)))
                .frame(width: 7, height: 7)
                .shadow(color: model.connected ? .green.opacity(0.45) : .clear, radius: 5)

            Text(model.connected ? model.deviceModel : (model.isBusy ? "Connecting" : "Waiting for phone"))
                .font(.system(size: 11, weight: .medium))
                .lineLimit(1)

            if model.isBusy {
                ProgressView()
                    .controlSize(.mini)
                    .scaleEffect(0.75)
            }
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 8)
        .background(.thinMaterial, in: Capsule())
        .overlay(Capsule().strokeBorder(Color.primary.opacity(0.07), lineWidth: 1))
        .accessibilityElement(children: .combine)
    }

    private var storageIndicator: some View {
        VStack(alignment: .leading, spacing: 5) {
            HStack(spacing: 4) {
                Text("Storage")
                    .foregroundStyle(.secondary)
                Text("\(formatBytes(model.storageFree)) free")
                    .foregroundStyle(.primary.opacity(0.82))
            }
            .font(.system(size: 10, weight: .medium))
            .lineLimit(1)

            ProgressView(value: storageFraction)
                .tint(.teal)
                .frame(width: 112)
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 7)
        .background(.thinMaterial, in: RoundedRectangle(cornerRadius: 13, style: .continuous))
        .overlay {
            RoundedRectangle(cornerRadius: 13, style: .continuous)
                .strokeBorder(Color.primary.opacity(0.07), lineWidth: 1)
        }
        .help("\(formatBytes(model.storageFree)) free of \(formatBytes(model.storageCapacity))")
    }

    private var storageFraction: Double {
        guard model.storageCapacity > 0 else { return 0 }
        return min(max(Double(model.storageCapacity - min(model.storageFree, model.storageCapacity)) / Double(model.storageCapacity), 0), 1)
    }

    private var localPane: some View {
        VStack(alignment: .leading, spacing: 0) {
            paneHeading(
                title: "Mac",
                subtitle: model.localPathLabel,
                symbol: "desktopcomputer",
                accent: .indigo
            ) {
                model.goUpLocal()
            } canGoUp: {
                model.canGoUpLocally
            }

            Rectangle()
                .fill(Color.primary.opacity(0.07))
                .frame(height: 1)
                .padding(.top, 14)
                .padding(.bottom, 8)

            List(selection: $model.localSelection) {
                ForEach(model.localEntries) { entry in
                    FileRow(
                        name: entry.name,
                        isFolder: entry.isFolder,
                        size: entry.size,
                        isSelected: model.localSelection.contains(entry.id)
                    ) {
                        model.enterLocal(entry)
                    }
                    .tag(entry.id)
                    .listRowInsets(EdgeInsets(top: 2, leading: 8, bottom: 2, trailing: 8))
                    .listRowSeparator(.hidden)
                    .listRowBackground(Color.clear)
                }
            }
            .listStyle(.plain)
            .scrollContentBackground(.hidden)
            .background(Color.clear)
        }
        .padding(16)
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .glassSurface(cornerRadius: 25)
    }

    private var phonePane: some View {
        VStack(alignment: .leading, spacing: 0) {
            paneHeading(
                title: "Phone",
                subtitle: model.connected ? model.phonePath : "USB device",
                symbol: "iphone",
                accent: .teal
            ) {
                model.goUpPhone()
            } canGoUp: {
                model.connected && model.phonePath != "/"
            }

            Rectangle()
                .fill(Color.primary.opacity(0.07))
                .frame(height: 1)
                .padding(.top, 14)
                .padding(.bottom, 8)

            if model.connected {
                List(selection: $model.phoneSelection) {
                    ForEach(model.phoneEntries) { entry in
                        FileRow(
                            name: entry.name,
                            isFolder: entry.isFolder,
                            size: entry.size,
                            isSelected: model.phoneSelection.contains(entry.handle)
                        ) {
                            model.enterPhone(entry)
                        }
                        .tag(entry.handle)
                        .listRowInsets(EdgeInsets(top: 2, leading: 8, bottom: 2, trailing: 8))
                        .listRowSeparator(.hidden)
                        .listRowBackground(Color.clear)
                    }
                }
                .listStyle(.plain)
                .scrollContentBackground(.hidden)
                .background(Color.clear)
                .transition(.opacity)
            } else {
                waitingState
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
                    .transition(.opacity)
            }
        }
        .padding(16)
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .glassSurface(cornerRadius: 25)
    }

    private func paneHeading(
        title: String,
        subtitle: String,
        symbol: String,
        accent: Color,
        action: @escaping () -> Void,
        canGoUp: @escaping () -> Bool
    ) -> some View {
        HStack(spacing: 11) {
            Image(systemName: symbol)
                .font(.system(size: 13, weight: .semibold))
                .foregroundStyle(accent)
                .frame(width: 34, height: 34)
                .background(accent.opacity(0.12), in: RoundedRectangle(
                    cornerRadius: 11,
                    style: .continuous
                ))

            VStack(alignment: .leading, spacing: 3) {
                Text(title)
                    .font(.system(size: 13, weight: .semibold))

                Text(subtitle)
                    .font(.system(size: 10, weight: .regular))
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
                    .truncationMode(.middle)
            }

            Spacer(minLength: 8)

            GlassIconButton(symbol: "arrow.up", title: "Go to parent folder", action: action)
                .disabled(!canGoUp())
        }
    }

    private var waitingState: some View {
        VStack(spacing: 13) {
            Spacer(minLength: 0)

            WaitingPulse()

            Text("Your phone will appear here")
                .font(.system(size: 15, weight: .medium, design: .rounded))
                .tracking(-0.15)

            Text("Unlock your phone and choose “Transfer files”\nfrom the USB notification.")
                .font(.system(size: 11))
                .foregroundStyle(.secondary)
                .multilineTextAlignment(.center)
                .lineSpacing(3)

            Button {
                model.connect()
            } label: {
                Label("Connect", systemImage: "cable.connector")
                    .font(.system(size: 11, weight: .semibold))
                    .foregroundStyle(.primary)
                    .padding(.horizontal, 14)
                    .padding(.vertical, 9)
                    .background(.thinMaterial, in: Capsule())
                    .overlay(Capsule().strokeBorder(Color.primary.opacity(0.08), lineWidth: 1))
            }
            .buttonStyle(.plain)
            .disabled(model.isBusy)
            .padding(.top, 3)

            Spacer(minLength: 0)
        }
        .frame(maxWidth: .infinity)
    }

    private var footer: some View {
        HStack(spacing: 12) {
            HStack(spacing: 8) {
                GlassIconButton(
                    symbol: "arrow.up",
                    title: "Upload selected files to phone",
                    prominent: true
                ) {
                    model.uploadSelected()
                }
                .disabled(model.isBusy || !model.connected || model.localSelection.isEmpty)

                Text("Upload")
                    .font(.system(size: 11, weight: .medium))
                    .foregroundStyle(.secondary)

                Rectangle()
                    .fill(Color.primary.opacity(0.12))
                    .frame(width: 1, height: 22)
                    .padding(.horizontal, 4)

                GlassIconButton(
                    symbol: "arrow.down",
                    title: "Download selected files to Mac",
                    prominent: true
                ) {
                    model.downloadSelected()
                }
                .disabled(model.isBusy || !model.connected || model.phoneSelection.isEmpty)

                Text("Download")
                    .font(.system(size: 11, weight: .medium))
                    .foregroundStyle(.secondary)
            }

            Spacer(minLength: 12)

            GlassIconButton(symbol: "folder.badge.plus", title: "New folder") {
                model.showNewFolderPrompt = true
            }
            .disabled(model.isBusy || !model.connected)

            GlassIconButton(symbol: "trash", title: "Delete selected", role: .destructive) {
                model.showDeleteConfirmation = true
            }
            .disabled(model.isBusy || !model.connected || model.phoneSelection.isEmpty)
        }
        .padding(.horizontal, 14)
        .padding(.vertical, 10)
        .glassSurface(cornerRadius: 19)
    }

    private func transferCapsule(progress: Double) -> some View {
        HStack(spacing: 12) {
            Image(systemName: "arrow.left.arrow.right")
                .font(.system(size: 12, weight: .semibold))
                .foregroundStyle(Color.accentColor)

            VStack(alignment: .leading, spacing: 6) {
                HStack(spacing: 12) {
                    Text(model.progressName.isEmpty ? "Transferring…" : model.progressName)
                        .font(.system(size: 11, weight: .medium))
                        .lineLimit(1)

                    Spacer(minLength: 8)

                    Text("\(Int(progress * 100))%")
                        .font(.system(size: 10, weight: .medium, design: .rounded))
                        .monospacedDigit()
                        .foregroundStyle(.secondary)
                }

                ProgressView(value: progress)
                    .tint(.accentColor)
                    .frame(width: 230)
            }
        }
        .padding(.horizontal, 16)
        .padding(.vertical, 12)
        .frame(width: 310)
        .glassSurface(cornerRadius: 17)
        .accessibilityElement(children: .combine)
    }
}
