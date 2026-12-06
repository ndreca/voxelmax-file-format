import Foundation
import VXSceneFormat

@_cdecl("vmax_convert")
public func convert(_ kind: UInt32, _ encoding: UInt32, _ bytes: UnsafePointer<UInt8>?, _ count: Int,
                    _ out: UnsafeMutablePointer<UnsafeMutablePointer<UInt8>?>?,
                    _ size: UnsafeMutablePointer<Int>?) -> Int32 {
    guard let out, let size else { return 1 }
    out.pointee = nil
    size.pointee = 0
    guard let bytes, count > 0, let kind = ObjectTranscoder.Kind(rawValue: kind),
          let encoding = ObjectTranscoder.Encoding(rawValue: encoding) else { return 1 }
    do {
        let result = try ObjectTranscoder.convert(Data(bytes: bytes, count: count), kind: kind, to: encoding)
        let allocation = UnsafeMutablePointer<UInt8>.allocate(capacity: result.count)
        result.copyBytes(to: allocation, count: result.count)
        out.pointee = allocation
        size.pointee = result.count
        return 0
    } catch { return 2 }
}

@_cdecl("vmax_release")
public func release(_ pointer: UnsafeMutablePointer<UInt8>?) {
    pointer?.deallocate()
}
