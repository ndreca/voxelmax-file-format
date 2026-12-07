import Foundation
import VXSceneFormat

// x, y and z of each Morton index: axis bit b sits at bit 3b + axis.
let axes: [(UInt64, UInt64, UInt64)] = (0..<32768).map { m in
    var a: [UInt64] = [0, 0, 0]
    for b in 0..<5 {
        for k in 0..<3 { a[k] |= UInt64((m >> (3 * b + k)) & 1) << b }
    }
    return (a[0], a[1], a[2])
}

// Decode every snapshot of the files, then walk every voxel pair with a colour, summing
// x << 36 | y << 26 | z << 16 | layer << 8 | colour modulo 2^64, as the portable readers' read mode does.
func read(_ kind: String, _ names: ArraySlice<String>) throws {
    var held: [[HistorySnapshot]] = []
    for name in names {
        let input = try Data(contentsOf: URL(fileURLWithPath: name))
        if kind == "history" {
            held.append(try ObjectSnapshotsFile.isNewFormat(input) ? ObjectSnapshotsFile.decode(input) : ObjectSnapshotsFile.v1Snapshots(input))
        } else if ObjectContentsFile.isNewFormat(input) {
            let file = try ObjectContentsFile.decode(input)
            _ = try PropertyListSerialization.propertyList(from: file.metadata, format: nil)
            held.append(file.snapshots)
        } else {
            held.append(try ObjectContentsFile.v1Contents(input).snapshots)
        }
    }
    var snapshots = 0, voxels = 0, occupied = 0
    var sum: UInt64 = 0
    for s in held.joined() {
        snapshots += 1
        guard let v = s.voxels else { continue }
        voxels += v.count
        let c = axes[s.chunk]
        v.data.withUnsafeBytes { raw in
            let bytes = raw.bindMemory(to: UInt8.self)
            for i in 0..<v.count where bytes[2 * i + 1] != 0 {
                let p = axes[v.first + i]
                let x = 32 * c.0 + p.0, y = 32 * c.1 + p.1, z = 32 * c.2 + p.2
                sum &+= x << 36 | y << 26 | z << 16 | UInt64(bytes[2 * i]) << 8 | UInt64(bytes[2 * i + 1])
                occupied += 1
            }
        }
    }
    print("snapshots \(snapshots) voxels \(voxels) occupied \(occupied) sum \(sum)")
}

// Convert only the object file named by the caller. Never overwrite a destination.
func run(_ args: [String]) throws {
    if args.count >= 3, ["contents", "history"].contains(args[0]), args[1] == "read" {
        return try read(args[0], args.dropFirst(2))
    }
    guard args.count == 4, ["contents", "history"].contains(args[0]),
        ["compact", "original", "plist"].contains(args[1])
    else { throw CLIError.usage }
    let path = URL(fileURLWithPath: args[2])
    let input = try Data(contentsOf: path)
    let encoding: ObjectTranscoder.Encoding
    switch args[1] {
    case "compact": encoding = .compact
    case "original": encoding = .original
    default: encoding = .binaryPlist
    }
    let kind: ObjectTranscoder.Kind = args[0] == "contents" ? .contents : .history
    let result = try ObjectTranscoder.convert(input, kind: kind, to: encoding)
    try result.write(to: URL(fileURLWithPath: args[3]), options: .withoutOverwriting)
}

enum CLIError: Error { case usage }
do {
    try run(Array(CommandLine.arguments.dropFirst()))
} catch {
    let message = error is CLIError ? "usage: vmax-object (contents|history) (compact|original|plist) INPUT NEW_OUTPUT | vmax-object (contents|history) read INPUT..." : String(describing: error)
    FileHandle.standardError.write(Data((message + "\n").utf8))
    exit(1)
}
