import Foundation

final class WorkCounter: @unchecked Sendable {
    private let lock = NSLock()
    private var next = 0
    private var firstError: Error?

    func take() -> Int {
        lock.lock()
        defer { lock.unlock() }
        let i = next
        next += 1
        return i
    }

    func fail(_ e: Error) {
        lock.lock()
        if firstError == nil { firstError = e }
        lock.unlock()
    }

    var error: Error? {
        lock.lock()
        defer { lock.unlock() }
        return firstError
    }
}

public final class ResultSlots<T>: @unchecked Sendable {
    let buffer: UnsafeMutableBufferPointer<T?>

    public init(_ n: Int) {
        buffer = .allocate(capacity: max(n, 1))
        buffer.initialize(repeating: nil)
    }

    deinit {
        buffer.deinitialize()
        buffer.deallocate()
    }

    public subscript(i: Int) -> T? {
        get { buffer[i] }
        set { buffer[i] = newValue }
    }

    public func values(_ n: Int) -> [T] { (0..<n).compactMap { buffer[$0] } }
}

public enum Parallel {
    public static var cores: Int { ProcessInfo.processInfo.activeProcessorCount }

    public static func forEach(_ n: Int, threads: Int, _ body: (Int) throws -> Void) throws {
        if n == 0 { return }
        if threads <= 1 || n == 1 {
            for i in 0..<n { try body(i) }
            return
        }
        let counter = WorkCounter()
        withoutActuallyEscaping(body) { body in
            DispatchQueue.concurrentPerform(iterations: min(threads, n)) { _ in
                while counter.error == nil {
                    let i = counter.take()
                    if i >= n { break }
                    do { try body(i) } catch { counter.fail(error) }
                }
            }
        }
        if let e = counter.error { throw e }
    }

    public static func map<T>(_ n: Int, threads: Int, _ body: (Int) throws -> T) throws -> [T] {
        if n <= 1 || threads <= 1 { return try (0..<n).map(body) }
        if n <= threads {
            let slots = ResultSlots<Result<T, Error>>(n)
            DispatchQueue.concurrentPerform(iterations: n) { i in
                slots[i] = Result { try body(i) }
            }
            return try (0..<n).map { try slots[$0]!.get() }
        }
        let slots = ResultSlots<T>(n)
        try forEach(n, threads: threads) { i in slots[i] = try body(i) }
        return slots.values(n)
    }
}
