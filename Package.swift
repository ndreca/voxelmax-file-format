// swift-tools-version: 6.0
import PackageDescription

let package = Package(
    name: "VXSceneFormat",
    platforms: [.macOS(.v14), .iOS(.v16), .macCatalyst(.v16)],
    products: [
        .library(name: "VXSceneBridge", type: .dynamic, targets: ["VXSceneBridge"]),
        .executable(name: "vmax-object", targets: ["VMaxObject"]),
        .library(name: "VXSceneFormat", targets: ["VXSceneFormat"]),
    ],
    targets: [
        .target(name: "VXSceneBytes"),
        .target(name: "VXSceneFormat", dependencies: ["VXSceneBytes"]),
        .target(name: "VXSceneBridge", dependencies: ["VXSceneFormat"]),
        .executableTarget(name: "VMaxObject", dependencies: ["VXSceneFormat"]),
        .testTarget(name: "VXSceneFormatTests", dependencies: ["VXSceneFormat"]),
    ],
    swiftLanguageModes: [.v5]
)
