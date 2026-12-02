// swift-tools-version: 6.0
import PackageDescription

let package = Package(
    name: "Saxon",
    platforms: [.macOS(.v15)],
    products: [
        .executable(name: "Saxon", targets: ["Saxon"]),
    ],
    targets: [
        .executableTarget(
            name: "Saxon",
            path: "Saxon",
            exclude: ["Assets.xcassets", "Info.plist", "Resources"]
        ),
    ],
    swiftLanguageModes: [.v5]
)
