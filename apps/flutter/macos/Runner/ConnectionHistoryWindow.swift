import Cocoa
import CryptoKit
import FlutterMacOS
import SwiftUI

struct HistoryEntry: Codable {
  enum Kind: String, Codable {
    case control, files, tool, display
    var label: String {
      switch self {
      case .control: return "远程控制"
      case .files: return "文件传输"
      case .tool: return "远程工具"
      case .display: return "无线副屏"
      }
    }
  }

  let id: String
  let name: String
  let incoming: Bool
  let kind: Kind
  let watchOnly: Bool?
  var typeLabel: String { watchOnly == true ? "仅观看" : kind.label }
  let start: Int64
  var end: Int64?

  init?(_ values: [String: Any], end: Int64? = nil) {
    guard let id = values["id"] as? String, id.count <= 128,
          let name = values["name"] as? String, !name.isEmpty, name.count <= 96,
          let incoming = values["incoming"] as? Bool,
          let raw = values["kind"] as? String, let kind = Kind(rawValue: raw),
          let start = (values["start"] as? NSNumber)?.int64Value, start > 0 else { return nil }
    self.id = id
    self.name = name
    self.incoming = incoming
    self.kind = kind
    self.watchOnly = kind == .control && values["watchOnly"] as? Bool == true ? true : nil
    self.start = start
    self.end = end.map { max(start, $0) }
  }

  func matches(_ query: String, direction: Int) -> Bool {
    guard direction == 0 || direction == (incoming ? 2 : 1) else { return false }
    let text = query.trimmingCharacters(in: .whitespacesAndNewlines)
    return text.isEmpty || name.localizedCaseInsensitiveContains(text)
      || id.localizedCaseInsensitiveContains(text.filter { !$0.isWhitespace })
  }

  func duration(at date: Date) -> String {
    let stop = end ?? Int64(date.timeIntervalSince1970 * 1000)
    let seconds = max(0, stop - start) / 1000
    return String(format: "%02lld:%02lld:%02lld", seconds / 3600, seconds / 60 % 60, seconds % 60)
  }
}

// Confined to a single serial I/O queue. Live entries are checkpointed as
// ended at the last observation, never restored as online after a restart.
final class ConnectionHistoryArchive {
  static let limit = 200
  private let file: URL?
  private var loaded = false
  private var ended: [HistoryEntry] = []
  private var live: [HistoryEntry] = []
  private(set) var warning = ""
  private var readFailed = false

  init(scope: String, preview: Bool, directory: URL? = nil) {
    if preview {
      file = nil
      let now = Int64(Date().timeIntervalSince1970 * 1000)
      for (i, name) in ["设计工作站", "书房的 Mac mini", "MacBook Air", "办公室电脑"].enumerated() {
        let stop = now - Int64([540, 4800, 91000, 158000][i]) * 1000
        let row = HistoryEntry([
          "name": name, "id": "12001000\(i + 1)", "incoming": i % 2 == 1,
          "kind": i == 1 || i == 2 ? "files" : "control",
          "start": stop - Int64([1507, 83, 384, 4278][i]) * 1000,
        ], end: stop)
        if let row { ended.append(row) }
      }
      return
    }
    let root = directory ?? FileManager.default.homeDirectoryForCurrentUser
      .appendingPathComponent("Library/Application Support/Farlink/ConnectionHistory", isDirectory: true)
    let digest = SHA256.hash(data: Data(scope.utf8)).map { String(format: "%02x", $0) }.joined()
    file = root.appendingPathComponent("v1-\(digest).json")
  }

  var rows: [HistoryEntry] {
    live.sorted { $0.start > $1.start } + ended
  }

  private func load() {
    guard !loaded, let file else { return }
    loaded = true
    do {
      let info = try file.resourceValues(forKeys: [.fileSizeKey, .isRegularFileKey, .isSymbolicLinkKey])
      guard info.isRegularFile == true, info.isSymbolicLink != true,
            let size = info.fileSize, size <= 1_048_576 else { throw CocoaError(.fileReadCorruptFile) }
      let decoded = try JSONDecoder().decode([HistoryEntry].self, from: Data(contentsOf: file))
      ended = Array(decoded.filter {
        $0.start > 0 && ($0.end ?? 0) >= $0.start && $0.id.count <= 128 && $0.name.count <= 96
      }.prefix(Self.limit))
    } catch CocoaError.fileReadNoSuchFile {
      return
    } catch {
      // Keep an unreadable archive intact until an explicit clear.
      readFailed = true
      warning = "无法读取本地记录，新记录暂存于内存"
    }
  }

  func update(live: [HistoryEntry], finished: [HistoryEntry], now: Int64, persist: Bool) {
    load()
    self.live = live
    if !finished.isEmpty {
      ended = Array((finished + ended).sorted { ($0.end ?? 0) > ($1.end ?? 0) }.prefix(Self.limit))
    }
    if persist && !readFailed { save(now: now) }
  }

  func clear(now: Int64) {
    let previous = ended
    ended = []
    if save(now: now) {
      readFailed = false
    } else {
      ended = previous
      warning = "清空失败，请检查本地存储权限"
    }
  }

  @discardableResult
  private func save(now: Int64) -> Bool {
    guard let file else { return true }
    let manager = FileManager.default
    do {
      if ended.isEmpty && live.isEmpty {
        // Never recursively remove a directory in place of a damaged file.
        if unlink(file.path) != 0 && errno != ENOENT {
          throw CocoaError(.fileWriteNoPermission)
        }
      } else {
        let folder = file.deletingLastPathComponent()
        try manager.createDirectory(at: folder, withIntermediateDirectories: true,
                                    attributes: [.posixPermissions: 0o700])
        let attributes = try manager.attributesOfItem(atPath: folder.path)
        guard attributes[.type] as? FileAttributeType == .typeDirectory else {
          throw CocoaError(.fileWriteNoPermission)
        }
        try manager.setAttributes([.posixPermissions: 0o700], ofItemAtPath: folder.path)
        let checkpoint = live.map { entry -> HistoryEntry in
          var row = entry
          row.end = max(entry.start, now)
          return row
        }
        let data = try JSONEncoder().encode(Array((checkpoint + ended).prefix(Self.limit)))
        try data.write(to: file, options: .atomic)
        try manager.setAttributes([.posixPermissions: 0o600], ofItemAtPath: file.path)
      }
      warning = ""
      return true
    } catch {
      warning = "无法保存到本机，新记录暂存于内存"
      return false
    }
  }
}

private final class HistoryModel: ObservableObject {
  @Published var rows: [HistoryEntry] = []
  @Published var query = ""
  @Published var direction = 0
  @Published var warning = ""
  @Published var loading = true
  @Published var accent = Color.accentColor
  var preview = false
  var clear: () -> Void = {}
}

private final class HistoryPanelWindow: NSWindow {
  var activity: () -> Void = {}
  private var lastActivity: TimeInterval = -1

  override func sendEvent(_ event: NSEvent) {
    switch event.type {
    case .keyDown, .leftMouseDown, .rightMouseDown, .scrollWheel, .leftMouseDragged:
      if event.timestamp - lastActivity >= 1 {
        lastActivity = event.timestamp
        activity()
      }
    default: break
    }
    super.sendEvent(event)
  }
}

/// Registered once per Flutter engine. Only an explicit "show" may order the
/// window front. Closing, locking or changing accounts invalidates pending UI.
final class ConnectionHistoryWindow: NSObject, NSWindowDelegate {
  private let io = DispatchQueue(label: "cn.farlink.app.connection-history", qos: .utility)
  private var archive: ConnectionHistoryArchive?
  private var owner: String?
  private var window: HistoryPanelWindow?
  private var model: HistoryModel?
  private let channel: FlutterMethodChannel

  private init(_ channel: FlutterMethodChannel) {
    self.channel = channel
    super.init()
  }

  static func register(with messenger: FlutterBinaryMessenger) {
    let channel = FlutterMethodChannel(name: "cn.farlink.app/connection-history", binaryMessenger: messenger)
    let controller = ConnectionHistoryWindow(channel)
    channel.setMethodCallHandler { call, result in
      switch call.method {
      case "hide":
        controller.dismiss()
        result(true)
      case "update", "show":
        guard let args = call.arguments as? [String: Any] else { result(false); return }
        result(controller.receive(args, show: call.method == "show"))
      default: result(FlutterMethodNotImplemented)
      }
    }
  }

  private func receive(_ args: [String: Any], show: Bool) -> Bool {
    guard let scope = args["scope"] as? String, !scope.isEmpty,
          let now = (args["now"] as? NSNumber)?.int64Value,
          let active = args["live"] as? [[String: Any]],
          let finished = args["ended"] as? [[String: Any]] else { return false }
    #if FARLINK_PREVIEW
    let preview = true
    let key = "preview/" + scope
    #else
    let preview = args["preview"] as? Bool != false
    let key = (preview ? "preview/" : "local/") + scope
    #endif
    if owner != key {
      dismiss()
      owner = key
      archive = ConnectionHistoryArchive(scope: scope, preview: preview)
    }
    guard let archive else { return false }
    if show && window == nil { createWindow(preview: preview) }
    if let window, let model {
      switch args["theme"] as? String {
      case "dark": window.appearance = NSAppearance(named: .darkAqua)
      case "light": window.appearance = NSAppearance(named: .aqua)
      default: window.appearance = nil
      }
      if let light = args["light"] as? NSNumber, let dark = args["dark"] as? NSNumber {
        model.accent = Color(nsColor: NSColor(name: nil) { appearance in
          let rgb = (appearance.bestMatch(from: [.aqua, .darkAqua]) == .darkAqua ? dark : light).uint32Value
          return NSColor(srgbRed: CGFloat(rgb >> 16 & 255) / 255, green: CGFloat(rgb >> 8 & 255) / 255,
                         blue: CGFloat(rgb & 255) / 255, alpha: 1)
        })
      }
      if show {
        if window.isMiniaturized { window.deminiaturize(nil) }
        window.makeKeyAndOrderFront(nil)
      }
    }
    let live = active.compactMap { HistoryEntry($0) }
    let endedAt = (args["endedAt"] as? NSNumber)?.int64Value ?? now
    let ended = finished.compactMap { HistoryEntry($0, end: endedAt) }
    enqueue(archive) {
      archive.update(live: live, finished: ended, now: now, persist: !show && (!live.isEmpty || !ended.isEmpty))
    }
    return true
  }

  private func enqueue(_ archive: ConnectionHistoryArchive, operation: @escaping () -> Void) {
    io.async { [weak model] in
      operation()
      guard let model else { return }
      let rows = archive.rows
      let warning = archive.warning
      DispatchQueue.main.async { [weak model] in
        model?.rows = rows
        model?.warning = warning
        model?.loading = false
      }
    }
  }

  private func createWindow(preview: Bool) {
    let model = HistoryModel()
    model.preview = preview
    model.clear = { [weak self] in self?.confirmClear() }
    let window = HistoryPanelWindow(contentRect: NSRect(x: 0, y: 0, width: 844, height: 516),
      styleMask: [.titled, .closable, .miniaturizable, .resizable], backing: .buffered, defer: false)
    window.title = "连接记录"
    window.isReleasedWhenClosed = false
    window.isRestorable = false
    window.tabbingMode = .disallowed
    window.contentView = NSHostingView(rootView: HistoryView(model: model))
    window.contentMinSize = NSSize(width: 718, height: 352)
    window.activity = { [weak self] in self?.channel.invokeMethod("activity", arguments: nil) }
    window.delegate = self
    window.center()
    self.model = model
    self.window = window
  }

  private func confirmClear() {
    guard let window, let archive, window.attachedSheet == nil else { return }
    let alert = NSAlert()
    alert.messageText = "清空已结束的连接记录？"
    alert.informativeText = "将删除当前账号和服务器下的所有已结束记录，包括筛选结果之外的记录。在线连接不受影响。此操作无法撤销。"
    alert.addButton(withTitle: "取消")
    alert.addButton(withTitle: "清空记录").hasDestructiveAction = true
    alert.beginSheetModal(for: window) { [weak self, weak window] response in
      guard response == .alertSecondButtonReturn, let self, let window,
            self.window === window, self.archive === archive else { return }
      let now = Int64(Date().timeIntervalSince1970 * 1000)
      self.enqueue(archive) { archive.clear(now: now) }
    }
  }

  private func dismiss() {
    guard let window else { return }
    window.orderOut(nil)
    if let sheet = window.attachedSheet { window.endSheet(sheet, returnCode: .cancel) }
    window.close()
  }

  func windowWillClose(_ notification: Notification) {
    guard let closing = notification.object as? NSWindow, closing === window else { return }
    closing.contentView = nil
    model = nil
    window = nil
  }
}

private struct HistoryView: View {
  @ObservedObject var model: HistoryModel
  @FocusState private var searching: Bool

  private var controls: some View {
    HStack(spacing: 14) {
      Picker("连接方向", selection: $model.direction) {
        Text("全部").tag(0)
        Text("主控").tag(1)
        Text("被控").tag(2)
      }
      .pickerStyle(.segmented).labelsHidden().frame(width: 198, alignment: .leading)
      Spacer()
      HStack(spacing: 6) {
        Image(systemName: "magnifyingglass").foregroundStyle(.secondary)
        TextField("搜索设备名称或 ID", text: $model.query)
          .textFieldStyle(.plain).focused($searching)
        if !model.query.isEmpty {
          Button { model.query = ""; searching = true } label: {
            Image(systemName: "xmark.circle.fill").foregroundStyle(.secondary)
          }.buttonStyle(.plain).accessibilityLabel("清除搜索")
        }
      }
      .padding(.horizontal, 9).frame(width: 230, height: 26)
      .background(Color.primary.opacity(0.055), in: RoundedRectangle(cornerRadius: 7))
      .overlay(RoundedRectangle(cornerRadius: 7).stroke(searching ? model.accent : Color.clear, lineWidth: 2))
      .onTapGesture { searching = true }
      Button(action: model.clear) {
        Label("清空记录", systemImage: "trash")
      }
      .disabled(model.loading || (model.warning.isEmpty && !model.rows.contains { $0.end != nil }))
      .help("清空所有已结束的连接记录")
    }
    .padding(.horizontal, 20).padding(.vertical, 14)
    .background(Color(nsColor: .windowBackgroundColor))
  }

  private var header: some View {
    HStack(spacing: 12) {
      Text("设备").frame(maxWidth: .infinity, alignment: .leading)
      Text("开始时间").frame(width: 138, alignment: .leading)
      Text("方向").frame(width: 60, alignment: .leading)
      Text("类型").frame(width: 80, alignment: .leading)
      Text("时长").frame(width: 76, alignment: .leading)
      Text("状态").frame(width: 66, alignment: .leading)
    }
    .font(.system(size: 12, weight: .medium)).foregroundStyle(.secondary)
    .padding(.horizontal, 22).frame(height: 32)
    .background(Color.primary.opacity(0.025))
  }

  @ViewBuilder private func empty(filtered: Bool) -> some View {
    VStack(spacing: 9) {
      if model.loading {
        ProgressView().controlSize(.small)
      } else {
        Image(systemName: filtered ? "magnifyingglass" : "clock.arrow.circlepath")
          .font(.system(size: 32, weight: .light)).foregroundStyle(.secondary)
        Text(filtered ? "没有匹配的连接" : "暂无连接记录").font(.headline)
        if filtered {
          Button("重置筛选") { model.query = ""; model.direction = 0 }
        } else {
          Text("远程控制和文件传输建立连接后，会显示在这里。")
            .foregroundStyle(.secondary)
        }
      }
    }.frame(maxWidth: .infinity, maxHeight: .infinity)
  }

  var body: some View {
    let direction = model.direction
    let query = model.query
    let rows = model.rows.filter { $0.matches(query, direction: direction) }
    let filtered = direction != 0 || !query.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
    VStack(spacing: 0) {
      controls
      Divider()
      header
      Divider()
      if rows.isEmpty {
        empty(filtered: filtered)
      } else {
        ScrollView {
          LazyVStack(spacing: 0) {
            ForEach(rows.indices, id: \.self) { index in
              HistoryLine(row: rows[index], accent: model.accent)
              Divider().padding(.leading, 22)
            }
          }
        }
        .id("\(direction)-\(query)")
      }
      Divider()
      HStack(spacing: 10) {
        Text(filtered ? "匹配 \(rows.count) 条" : "共 \(rows.count) 条")
        let online = rows.filter { $0.end == nil }.count
        if online > 0 { Text("\(online) 条在线") }
        Spacer()
        if !model.warning.isEmpty {
          Label(model.warning, systemImage: "exclamationmark.triangle").foregroundStyle(.orange)
        } else if model.preview {
          Text("预览数据 · 不写入本机")
        } else {
          Text("仅在本机保留最近 \(ConnectionHistoryArchive.limit) 条记录")
        }
      }
      .font(.system(size: 12)).foregroundStyle(.secondary)
      .padding(.horizontal, 20).frame(height: 34)
      .background(Color(nsColor: .windowBackgroundColor))
    }
    .background(Color(nsColor: .textBackgroundColor))
    .tint(model.accent)
    .environment(\.locale, Locale(identifier: "zh_CN"))
  }
}

private struct HistoryLine: View {
  let row: HistoryEntry
  let accent: Color
  private static let timestamp: DateFormatter = {
    let format = DateFormatter()
    format.locale = Locale(identifier: "zh_CN")
    format.dateFormat = "yyyy-MM-dd HH:mm:ss"
    return format
  }()

  private func time(_ ms: Int64) -> String {
    Self.timestamp.string(from: Date(timeIntervalSince1970: Double(ms) / 1000))
  }

  var body: some View {
    HStack(spacing: 12) {
      HStack(spacing: 10) {
        Image(systemName: row.watchOnly == true ? "eye" : row.kind == .files ? "folder" : row.kind == .tool ? "wrench" :
                row.kind == .display ? "display.2" : "desktopcomputer")
          .font(.system(size: 16)).foregroundStyle(accent)
          .frame(width: 32, height: 32)
          .background(accent.opacity(0.10), in: RoundedRectangle(cornerRadius: 8))
        VStack(alignment: .leading, spacing: 3) {
          Text(row.name).fontWeight(.medium).truncationMode(.middle)
          Text(row.id.isEmpty ? "局域网" : row.id)
            .font(.system(size: 11)).monospacedDigit().foregroundStyle(.secondary)
        }
      }
      .frame(maxWidth: .infinity, alignment: .leading)
      .help(row.id.isEmpty ? row.name : "\(row.name) · \(row.id)")
      Text(time(row.start)).font(.system(size: 12)).monospacedDigit()
        .frame(width: 138, alignment: .leading)
      HStack(spacing: 4) {
        Image(systemName: row.incoming ? "arrow.down.left" : "arrow.up.right")
          .foregroundStyle(row.incoming ? Color.secondary : accent)
        Text(row.incoming ? "被控" : "主控")
      }.frame(width: 60, alignment: .leading)
      Text(row.typeLabel).frame(width: 80, alignment: .leading)
      Group {
        if row.end == nil {
          TimelineView(.periodic(from: .now, by: 1)) { tick in Text(row.duration(at: tick.date)) }
        } else {
          Text(row.duration(at: .now))
        }
      }
      .font(.system(size: 12)).monospacedDigit().frame(width: 76, alignment: .leading)
      HStack(spacing: 6) {
        Circle().fill(row.end == nil ? Color.green : Color.secondary.opacity(0.55))
          .frame(width: 7, height: 7)
        Text(row.end == nil ? "在线" : "已结束")
          .foregroundStyle(row.end == nil ? Color.primary : Color.secondary)
      }
      .frame(width: 66, alignment: .leading)
      .help(row.end.map { "结束时间  \(time($0))" } ?? "连接中")
    }
    .font(.system(size: 13)).lineLimit(1)
    .padding(.horizontal, 22).frame(height: 58)
    .accessibilityElement(children: .combine)
  }
}
