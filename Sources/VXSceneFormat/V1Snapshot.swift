import Foundation

public enum V1Snapshot {
    public static let selectionType = 5

    public struct Decoded: Sendable {
        public var chunk: Int
        public var session: Int
        public var type: Int
        public var voxels: ChunkVoxels?
        public var valid: Bool
    }

    static func int(_ v: Any?) -> Int? { (v as? NSNumber)?.intValue }

    public static func decode(_ s: [String: Any]) throws -> Decoded {
        guard let id = s["id"] as? [String: Any], let st = s["st"] as? [String: Any] else { throw VXFormatError.malformed("snapshot entry") }
        guard let chunk = int(id["c"]), (0..<4096).contains(chunk) else { throw VXFormatError.malformed("snapshot chunk ID") }
        var d = Decoded(chunk: chunk, session: int(id["s"]) ?? 0, type: int(id["t"]) ?? 0, voxels: nil, valid: false)
        func w(_ k: String) -> Int? {
            guard let a = st[k] as? [NSNumber], a.count == 4 else { return nil }
            return a[3].intValue
        }
        let count = int(st["count"]) ?? 0
        let selected = int(st["scount"]) ?? 0
        guard count >= 0, selected >= 0 else { return d }
        guard count > 0 else {
            d.valid = true
            return d
        }
        let upper = ChunkVoxels.voxelsPerChunk - 1
        guard let mn = w("min"), let mx = w("max"), mn >= 0, mx >= mn, mx <= upper else { return d }
        let emn = w("emin") ?? mn, emx = w("emax") ?? mx
        if emx >= emn, emn < 0 || emx > upper { return d }
        var smn = 0, smx = -1
        if selected > 0 {
            guard let a = w("smin"), let b = w("smax"), a >= 0, b >= a, b <= upper else { return d }
            smn = a
            smx = b
        }
        let isSelection = d.type == selectionType
        let expected = isSelection ? (selected > 0 ? smx - smn + 1 : 0) : mx - mn + 1
        let ds = s["ds"] as? Data ?? Data()
        guard ds.count % 2 == 0, ds.count / 2 == expected else { return d }
        d.valid = true
        if expected > 0 { d.voxels = ChunkVoxels(first: isSelection ? smn : mn, data: ds) }
        return d
    }
}
