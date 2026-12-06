import Foundation

public struct ChunkVoxels: Equatable, Sendable {
    public static let edge = 32
    public static let voxelsPerChunk = 32 * 32 * 32

    public var first: Int
    public var data: Data

    public init(first: Int, data: Data) {
        precondition(data.count % 2 == 0)
        self.first = first
        self.data = data
    }

    public var count: Int { data.count / 2 }
    public var last: Int { first + count - 1 }

}
