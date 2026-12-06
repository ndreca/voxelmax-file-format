import Foundation

public struct ObjectVolumeChunk: Sendable {
    public let id: Int
    public let session: Int
    public let type: Int
    public let stats: SnapshotStats
    public let voxels: ChunkVoxels
    public let masks: SnapshotLayerMasks?
}

public struct ObjectVolume: Sendable {
    public let metadata: PlistValue
    public let palette: PlistValue?
    public let chunks: [ObjectVolumeChunk]
}
