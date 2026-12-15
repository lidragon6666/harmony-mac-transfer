// swift-tools-version: 5.9

import PackageDescription

let package = Package(
    name: "HarmonyTransfer",
    platforms: [
        .macOS(.v14)
    ],
    products: [
        .executable(
            name: "HarmonyTransfer",
            targets: ["HarmonyTransfer"]
        )
    ],
    targets: [
        .target(
            name: "CMtpCore",
            path: "src",
            exclude: [
                "main.cpp"
            ],
            sources: [
                "mtp.cpp",
                "usb_transport.cpp",
                "bridge.cpp"
            ],
            publicHeadersPath: "include",
            cxxSettings: [
                .define("HM_HAVE_LIBUSB"),
                .unsafeFlags(["-I/opt/homebrew/include"])
            ],
            linkerSettings: [
                .linkedLibrary("usb-1.0"),
                .unsafeFlags(["-L/opt/homebrew/lib"])
            ]
        ),
        .executableTarget(
            name: "HarmonyTransfer",
            dependencies: ["CMtpCore"],
            path: "app"
        )
    ],
    cxxLanguageStandard: .cxx17
)
