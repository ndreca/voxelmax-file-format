import Foundation
import VXSceneFormat

// Convert only the object file named by the caller. Never overwrite a destination.
func run(_ args: [String]) throws {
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
    let message = error is CLIError ? "usage: vmax-object (contents|history) (compact|original|plist) INPUT NEW_OUTPUT" : String(describing: error)
    FileHandle.standardError.write(Data((message + "\n").utf8))
    exit(1)
}
