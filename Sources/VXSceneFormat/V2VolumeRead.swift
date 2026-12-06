import Foundation

public struct V2VolumeChunk: Sendable {
    public let id: Int
    public let session: Int
    public let type: Int
    public let stats: SnapshotStats
    public let voxels: ChunkVoxels
    public let masks: SnapshotLayerMasks?
}

public struct V2VolumeRead: Sendable {
    public let metadata: PlistValue
    public let palette: PlistValue?
    public let chunks: [V2VolumeChunk]
}
