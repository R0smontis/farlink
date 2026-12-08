import Foundation

/// Serialize writes and deletions, and invalidate captures queued before a
/// clear or per-file removal so they cannot recreate a deleted preview.
final class ThumbnailFileStore {
    let directory: URL
    private let queue = DispatchQueue(label: "cn.farlink.mobile.thumbnails",
                                     qos: .utility)
    private let stateLock = NSLock()
    private var allGeneration: UInt64 = 0
    private var fileGenerations: [String: UInt64] = [:]

    private struct Token {
        let all: UInt64
        let file: UInt64
    }

    init(directory: URL) {
        self.directory = directory
    }

    func url(for fileName: String) -> URL {
        directory.appendingPathComponent(fileName, isDirectory: false)
    }

    private func token(for fileName: String) -> Token {
        stateLock.lock()
        defer { stateLock.unlock() }
        return Token(all: allGeneration,
                     file: fileGenerations[fileName, default: 0])
    }

    private func isCurrent(_ token: Token, fileName: String) -> Bool {
        stateLock.lock()
        defer { stateLock.unlock() }
        return token.all == allGeneration &&
            token.file == fileGenerations[fileName, default: 0]
    }

    private func invalidate(fileName: String) {
        stateLock.lock()
        fileGenerations[fileName, default: 0] &+= 1
        stateLock.unlock()
    }

    private func invalidateAll() {
        stateLock.lock()
        allGeneration &+= 1
        stateLock.unlock()
    }

    func save(fileName: String, makeData: @escaping () -> Data?,
              completion: @escaping (String?) -> Void) {
        let token = token(for: fileName)
        queue.async {
            let saved: String? = autoreleasepool {
                guard self.isCurrent(token, fileName: fileName),
                      let data = makeData(),
                      self.isCurrent(token, fileName: fileName) else {
                    return nil
                }
                do {
                    try FileManager.default.createDirectory(at: self.directory,
                                                            withIntermediateDirectories: true)
                    var directory = self.directory
                    var values = URLResourceValues()
                    values.isExcludedFromBackup = true
                    try directory.setResourceValues(values)
                    #if os(iOS)
                    try data.write(to: self.url(for: fileName),
                                   options: [.atomic, .completeFileProtection])
                    #else
                    try data.write(to: self.url(for: fileName), options: .atomic)
                    #endif
                    return fileName
                } catch {
                    return nil
                }
            }
            completion(self.isCurrent(token, fileName: fileName) ? saved : nil)
        }
    }

    func remove(fileName: String) {
        invalidate(fileName: fileName)
        queue.async { try? FileManager.default.removeItem(at: self.url(for: fileName)) }
    }

    func removeAll(completion: @escaping (Bool) -> Void) {
        invalidateAll()
        queue.async {
            do {
                if FileManager.default.fileExists(atPath: self.directory.path) {
                    try FileManager.default.removeItem(at: self.directory)
                }
                completion(true)
            } catch {
                completion(false)
            }
        }
    }
}
