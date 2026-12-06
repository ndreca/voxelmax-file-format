import Foundation
import VXSceneBytes

final class VoxelPlanes {
    let planes: UnsafeMutablePointer<UInt8>
    let packed: UnsafeMutablePointer<UInt8>

    init(capacity: Int) {
        let size = max(1, min(capacity, 2 * ChunkVoxels.voxelsPerChunk))
        planes = .allocate(capacity: size + (size + 15) / 16)
        packed = .allocate(capacity: size + 2)
    }

    deinit {
        planes.deallocate()
        packed.deallocate()
    }

    func pack(_ data: Data) -> (bytes: Data, occupied: Int) {
        data.withUnsafeBytes { raw in
            let input = raw.bindMemory(to: UInt8.self).baseAddress!
            let count = data.count / 2
            let bitmap = (count + 7) / 8
            let occupied = vx_sparse_planes(input, count, planes)
            let length: Int
            let samples: Int
            if bitmap + 2 * occupied < data.count {
                samples = occupied
                packed.update(from: planes, count: bitmap)
                length = bitmap + vx_pack_planes(planes + bitmap, occupied, packed + bitmap)
            } else {
                samples = count
                if occupied != count { vx_voxel_planes(input, count, planes + bitmap) }
                length = vx_pack_planes(planes + bitmap, count, packed)
            }
            return (length >= data.count ? data : Data(bytesNoCopy: packed, count: length, deallocator: .none), samples)
        }
    }
}
