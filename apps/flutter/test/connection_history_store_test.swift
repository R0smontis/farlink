// Standalone executable test. Compile alongside ConnectionHistoryWindow.swift
// with the FlutterMacOS framework on the import and runtime search paths.
import Foundation

@main
struct ConnectionHistoryStoreTest {
  static func main() throws {
    let manager = FileManager.default
    let root = manager.temporaryDirectory.appendingPathComponent(UUID().uuidString)
    defer { try? manager.removeItem(at: root) }
    let now: Int64 = 1_796_000_000_000
    let scope = "user@example.org:server"
    func archive(_ key: String = scope, preview: Bool = false) -> ConnectionHistoryArchive {
      ConnectionHistoryArchive(scope: key, preview: preview, directory: root)
    }
    func open(_ key: String = scope) -> ConnectionHistoryArchive {
      let store = archive(key)
      store.update(live: [], finished: [], now: now, persist: false)
      return store
    }
    func row(_ index: Int, online: Bool = false) -> HistoryEntry {
      HistoryEntry([
        "id": "123456789", "name": "Mac mini \(index)", "kind": "files",
        "start": now - 3612000, "incoming": true,
      ], end: online ? nil : now + Int64(index))!
    }
    let watch = HistoryEntry([
      "id": "123456789", "name": "Phone", "kind": "control", "watchOnly": true,
      "start": now, "incoming": false,
    ])!
    let restoredWatch = try JSONDecoder().decode(HistoryEntry.self, from: JSONEncoder().encode(watch))
    precondition(restoredWatch.typeLabel == "仅观看" && restoredWatch.kind.rawValue == "control")
    let oldData = Data(#"{"id":"123456789","name":"PC","kind":"control","incoming":true,"start":123}"#.utf8)
    let oldRow = try JSONDecoder().decode(HistoryEntry.self, from: oldData)
    precondition(oldRow.typeLabel == "远程控制")
    let preview = archive(preview: true)
    precondition(!preview.rows.isEmpty)
    preview.update(live: [], finished: [row(1)], now: now, persist: true)
    preview.clear(now: now)
    precondition(preview.rows.isEmpty && !manager.fileExists(atPath: root.path))

    let store = open()
    precondition(store.rows.isEmpty && store.warning.isEmpty, "Initial read: \(store.warning)")
    let online = row(0, online: true)
    let date = Date(timeIntervalSince1970: Double(now) / 1000)
    precondition(online.duration(at: date) == "01:00:12")
    precondition(online.matches("MAC mi", direction: 2))
    precondition(online.matches("123 456", direction: 0))
    precondition(!online.matches("Mac", direction: 1) && !online.matches("999", direction: 2))
    store.update(live: [online], finished: [row(1)], now: now, persist: true)
    precondition(store.warning.isEmpty, "First save: \(store.warning)")
    precondition(store.rows.count == 2 && store.rows.first?.end == nil)
    let files = try manager.contentsOfDirectory(at: root, includingPropertiesForKeys: nil)
    precondition(files.count == 1 && !files[0].lastPathComponent.contains("user"))
    let permissions = try manager.attributesOfItem(atPath: files[0].path)
    precondition(permissions[.posixPermissions] as? Int == 0o600)
    let folder = try manager.attributesOfItem(atPath: root.path)
    precondition(folder[.posixPermissions] as? Int == 0o700)
    let bytes = try Data(contentsOf: files[0])
    precondition(!String(decoding: bytes, as: UTF8.self).contains(scope))
    precondition(open("another-server").rows.isEmpty)
    let restored = open()
    precondition(restored.rows.count == 2 && restored.rows.first?.end == now)
    precondition(restored.rows.allSatisfy { $0.end != nil })

    let isolated = archive(preview: true)
    isolated.clear(now: now)
    let same = try Data(contentsOf: files[0])
    precondition(same == bytes && isolated.rows.isEmpty)
    store.clear(now: now)
    precondition(store.rows.count == 1 && store.rows.first?.end == nil)
    precondition(open().rows.count == 1)
    store.update(live: [], finished: [row(0)], now: now, persist: true)
    precondition(open().rows.count == 1)
    store.update(live: [], finished: (1...250).map { row($0) }, now: now, persist: true)
    let bounded = open()
    precondition(bounded.rows.count == 200 && bounded.rows.first?.name == "Mac mini 250")
    precondition(bounded.rows.last?.name == "Mac mini 51")
    bounded.clear(now: now)
    precondition(!manager.fileExists(atPath: files[0].path))
    try Data("broken".utf8).write(to: files[0])
    let corrupt = open()
    precondition(!corrupt.warning.isEmpty && corrupt.rows.isEmpty)
    corrupt.update(live: [], finished: [row(1)], now: now, persist: true)
    let raw = try Data(contentsOf: files[0])
    precondition(raw == Data("broken".utf8))
    corrupt.clear(now: now)
    precondition(corrupt.warning.isEmpty && !manager.fileExists(atPath: files[0].path))
    print("Connection history store checks passed")
  }
}
