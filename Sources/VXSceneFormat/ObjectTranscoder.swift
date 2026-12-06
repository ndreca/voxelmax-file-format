import Foundation

/// Convert one object contents/selection or active-history file. A .vmax directory
/// also contains independent manifests, palettes, history and animation files.
public enum ObjectTranscoder {
    public enum Kind: UInt32 { case contents = 2, history = 3 }
    public enum Encoding: UInt32 { case original = 1, compact = 2, binaryPlist = 3 }

    public static func convert(_ input: Data, kind: Kind, to encoding: Encoding) throws -> Data {
        let contents = kind == .contents
        let compact: Data
        if SceneFileEncoding.isNewFormat(input) {
            compact = input
            if encoding == .compact {
                if contents { try ObjectContentsFile.decode(input, metadata: { _ in }, each: { _ in }) }
                else { try ObjectSnapshotsFile.decode(input, each: { _ in }) }
            }
        } else {
            compact = try contents ? ObjectContentsFile.fromV1(input) : ObjectSnapshotsFile.fromV1(input)
        }
        if encoding == .compact { return compact }
        let original = try contents ? ObjectContentsFile.toV1(compact) : ObjectSnapshotsFile.toV1(compact)
        return try encoding == .original ? original : V1File.plist(original)
    }
}
