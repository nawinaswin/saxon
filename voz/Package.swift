// swift-tools-version: 6.1
import PackageDescription

let package = Package(
    name: "voz",
    platforms: [.macOS(.v15)],
    products: [
        .executable(name: "voz", targets: ["voz"])
    ],
    dependencies: [
        // The Xet trait makes the 467 MB model download in parallel
        // chunks instead of one stream; without it the SDK falls back
        // to plain HTTPS and works the same way.
        .package(url: "https://github.com/Desert-Ant-Labs/desert-ant-core.git",
                 from: "3.6.0", traits: ["Xet"])
    ],
    targets: [
        .executableTarget(
            name: "voz",
            dependencies: [
                .product(name: "Voz", package: "desert-ant-core")
            ]
        )
    ]
)
