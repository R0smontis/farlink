import SwiftUI

struct HomeToolbarState: Equatable {
  struct Device: Identifiable, Equatable {
    let id: String
    let name: String
    let online: Bool
    let pending: Bool
    let active: Bool
    let ios: Bool
  }
  let dark: Bool
  let signedIn: Bool
  let version: String
  let username: String
  let busy: Bool
  let accountError: Bool
  let accountTls: Bool
  let deviceCount: Int
  let canCheck: Bool
  let mobiles: [Device]

  init(_ fields: [String: Any] = [:]) {
    dark = fields["dark"] as? Bool == true
    signedIn = fields["signedIn"] as? Bool == true
    version = fields["version"] as? String ?? ""
    username = fields["username"] as? String ?? ""
    busy = fields["busy"] as? Bool == true
    accountError = fields["accountError"] as? Bool == true
    accountTls = fields["accountTls"] as? Bool == true
    deviceCount = fields["count"] as? Int ?? 0
    canCheck = fields["canCheck"] as? Bool == true
    mobiles = (fields["mobiles"] as? [[String: Any]] ?? []).compactMap { entry in
      guard let id = entry["id"] as? String, let name = entry["name"] as? String else { return nil }
      return Device(id: id, name: name, online: entry["online"] as? Bool == true,
                    pending: entry["pending"] as? Bool == true,
                    active: entry["active"] as? Bool == true,
                    ios: entry["ios"] as? Bool == true)
    }
  }
}

final class HomeToolbarModel: ObservableObject {
  @Published var state = HomeToolbarState()
}

struct HomeToolbarPanel: View {
  let tool: HomeTool
  @ObservedObject var model: HomeToolbarModel
  let action: (String, String?) -> Void
  @State private var expanded = true

  private var state: HomeToolbarState { model.state }

  var body: some View {
    Group {
      switch tool {
      case .account: account
      case .display: displays
      case .history: EmptyView()
      case .more: help
      }
    }
    .font(.system(size: 13))
    .fixedSize()
    .environment(\.colorScheme, state.dark ? .dark : .light)
  }

  private var account: some View {
    VStack(spacing: 0) {
      Image("HomeAvatar")
        .resizable()
        .frame(width: 52, height: 52)
        .accessibilityHidden(true)
        .padding(.top, 25)
      Text(state.signedIn ? state.username : "未登录")
        .font(.system(size: 16, weight: .semibold))
        .lineLimit(1)
        .truncationMode(.middle)
        .padding(.horizontal, 14)
        .padding(.vertical, 13)
      HStack(spacing: 6) {
        VStack(alignment: .leading, spacing: 2) {
          Text(state.signedIn ? "账号设备" : "登录 Farlink").font(.system(size: 14, weight: .medium))
          Text(syncDescription).font(.system(size: 11)).foregroundStyle(.secondary)
        }
        Spacer(minLength: 0)
        Button {
          action(state.signedIn ? (state.accountTls ? "certificate" : "sync") : "account", nil)
        } label: {
          Text(state.signedIn ? (state.accountTls ? "查看证书" : state.busy ? "同步中" : "立即同步") : "登录")
            .frame(minWidth: 46)
        }
        .disabled(state.busy)
        .accountButtonStyle()
      }
      .padding(.horizontal, 10)
      .frame(height: 52)
      .background {
        let shape = RoundedRectangle(cornerRadius: 5, style: .continuous)
        shape.fill(LinearGradient(
          colors: state.dark
            ? [Color(red: 0.32, green: 0.25, blue: 0.14), Color(red: 0.20, green: 0.17, blue: 0.14)]
            : [Color(red: 0.97, green: 0.87, blue: 0.64), Color(red: 1, green: 0.96, blue: 0.83),
               Color(red: 0.95, green: 0.85, blue: 0.62)],
          startPoint: .bottomLeading, endPoint: .topTrailing))
        Path { path in
          for x in stride(from: 92, through: 222, by: 13) {
            path.move(to: CGPoint(x: x, y: 0))
            path.addLine(to: CGPoint(x: x + 95, y: 52))
          }
        }
        .stroke(Color.orange.opacity(0.15), lineWidth: 0.75).clipShape(shape)
        shape.strokeBorder(Color.brown.opacity(0.26), lineWidth: 1)
      }
      .padding(.horizontal, 8)
      HStack(spacing: 0) {
        if !state.signedIn || state.accountError {
          Button("服务器设置") { action("network", nil) }.frame(maxWidth: .infinity)
          Divider().frame(height: 10)
        }
        Button("全部设备") { action("devices", nil) }.frame(maxWidth: .infinity)
      }
      .buttonStyle(.link)
      .padding(.horizontal, 15)
      .frame(height: 44)
    }
    .frame(width: 240)
    .overlay(alignment: .topTrailing) {
      if state.signedIn {
        Button {
          action("logout", nil)
        } label: {
          if let image = HomeArtwork.icon("top_user_info_logout") {
            Image(nsImage: image).resizable().frame(width: 20, height: 20)
          } else {
            Image(systemName: "rectangle.portrait.and.arrow.right")
          }
        }
        .buttonStyle(.plain)
        .disabled(state.busy)
        .help("退出登录")
        .accessibilityLabel("退出登录")
        .padding(12)
      }
    }
  }

  private var syncDescription: String {
    if !state.signedIn { return "同步设备与快速启动" }
    if state.accountTls { return "请核对服务器证书" }
    if state.accountError { return "同步失败，请重试" }
    return "已绑定 \(state.deviceCount) 台设备"
  }

  private var displays: some View {
    let online = state.mobiles.filter(\.online)
    let other = state.mobiles.filter { !$0.online }
    return VStack(alignment: .leading, spacing: 0) {
      VStack(alignment: .leading, spacing: 6) {
        Text("无线副屏").fontWeight(.semibold)
        Text("在同账号的手机或平板上打开 Farlink，点选在线设备即可将它用作这台 Mac 的触控副屏。")
          .font(.system(size: 12)).foregroundStyle(.secondary)
          .fixedSize(horizontal: false, vertical: true)
      }
      .padding(.horizontal, 14).padding(.top, 13).padding(.bottom, 6)
      Divider()
      HStack {
        Text("可连接设备").foregroundStyle(.secondary)
        Spacer()
        if state.signedIn {
          if state.busy {
            if !state.mobiles.isEmpty {
              Text("刷新中").font(.system(size: 11)).foregroundStyle(.secondary)
            }
            DisplaySpinner()
          } else {
            Button { action("sync", nil) } label: { Image("HomeRefresh") }
              .buttonStyle(.plain).help("刷新设备").accessibilityLabel("刷新设备")
          }
        } else {
          Button("登录账号") { action("account", nil) }.buttonStyle(.link)
        }
      }
      .padding(.horizontal, 14).frame(height: 32)
      if state.mobiles.isEmpty {
        Text(emptyDisplayDescription)
          .font(.system(size: 12)).foregroundStyle(.secondary)
          .frame(maxWidth: .infinity).frame(height: 52)
      } else {
        deviceList(online)
        if !other.isEmpty {
          Divider()
          Button {
            expanded.toggle()
          } label: {
            HStack {
              Text("其他设备")
              Spacer()
              Image(systemName: expanded ? "chevron.down" : "chevron.right")
                .font(.system(size: 11, weight: .semibold))
            }
            .padding(.horizontal, 14).frame(height: 31).contentShape(Rectangle())
          }
          .foregroundStyle(.secondary).buttonStyle(.plain)
          if expanded { deviceList(other) }
        }
      }
      if expanded && !other.isEmpty { Spacer().frame(height: 4) }
      Divider()
      Button { action("layout", nil) } label: {
        Text("布局方向").padding(.horizontal, 14)
          .frame(maxWidth: .infinity, minHeight: 40, alignment: .leading).contentShape(Rectangle())
      }
      .buttonStyle(.plain).help("打开系统显示器设置")
    }
    .frame(width: 282)
  }

  private var emptyDisplayDescription: String {
    if !state.signedIn { return "登录后查看同账号的手机和平板" }
    return state.busy ? "正在查找可连接设备…" : "暂无已绑定的移动设备"
  }

  @ViewBuilder
  private func deviceList(_ devices: [HomeToolbarState.Device]) -> some View {
    if !devices.isEmpty {
      let rows = ForEach(devices) { device in
        let hint = device.active ? "断开无线副屏连接" : device.online ? "开启无线副屏" : "查看设备详情"
        Button {
          if !device.pending {
            action(device.active ? "displayStop" : device.online ? "displayStart" : "device", device.id)
          }
        } label: {
          HStack(spacing: 4) {
            let platform = device.ios ? "ios" : "android"
            if let image = HomeArtwork.asset("icon_device_\(platform)_20_\(device.online ? "on" : "off")") {
              Image(nsImage: image).resizable().frame(width: 20, height: 20)
            }
            Text(device.name).lineLimit(1).truncationMode(.middle)
            Spacer(minLength: 0)
            if device.pending {
              DisplaySpinner()
              Text("连接中").font(.system(size: 11)).fixedSize()
            } else if device.active {
              Text("断开").font(.system(size: 12)).foregroundStyle(Color.accentColor)
            } else if device.online {
              Image(systemName: "display.2").foregroundStyle(Color.accentColor)
            }
          }
          .padding(.horizontal, 14).frame(height: 32).contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .disabled(device.pending)
        .help(device.pending ? "正在连接无线副屏" : hint)
        .accessibilityHint(device.pending ? "" : hint)
      }
      if devices.count > 4 {
        ScrollView { LazyVStack(spacing: 0) { rows } }.frame(height: 128)
      } else {
        VStack(spacing: 0) { rows }
      }
    }
  }

  private var help: some View {
    VStack(alignment: .leading, spacing: 12) {
      Text("帮助与反馈").fontWeight(.semibold)
      Link("使用指南", destination: URL(string: "https://github.com/R0smontis/farlink/blob/main/docs/USER_GUIDE.md")!)
      Link("在 GitHub 上反馈问题", destination: URL(string: "https://github.com/R0smontis/farlink/issues")!)
    }
    .padding(16)
  }
}

/// Derive the angle from the clock so popover updates and disabled device
/// buttons don't need to start or restart an implicit animation.
private struct DisplaySpinner: View {
  @Environment(\.accessibilityReduceMotion) private var reduceMotion

  var body: some View {
    TimelineView(.animation(minimumInterval: 1.0 / 30, paused: reduceMotion)) { tick in
      let elapsed = tick.date.timeIntervalSinceReferenceDate.truncatingRemainder(dividingBy: 0.9)
      Circle()
        .trim(from: 0, to: 0.75)
        .stroke(Color.accentColor, style: StrokeStyle(lineWidth: 2, lineCap: .round))
        .padding(1)
        .rotationEffect(.degrees(reduceMotion ? 0 : elapsed / 0.9 * 360))
    }
    .frame(width: 16, height: 16)
    .accessibilityHidden(true) // The accompanying text conveys the status.
  }
}

private extension View {
  @ViewBuilder
  func accountButtonStyle() -> some View {
    #if compiler(>=6.2)
    if #available(macOS 26.0, *) {
      buttonStyle(.glass)
    } else {
      buttonStyle(.bordered)
    }
    #else
    buttonStyle(.bordered)
    #endif
  }
}
