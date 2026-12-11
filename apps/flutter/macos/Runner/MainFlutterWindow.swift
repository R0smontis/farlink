import Cocoa
import FlutterMacOS

class MainFlutterWindow: NSWindow {
  override func awakeFromNib() {
    let flutterViewController = FlutterViewController()
    let windowFrame = self.frame
    self.contentViewController = flutterViewController
    self.setFrame(windowFrame, display: true)

    self.styleMask.insert(.fullSizeContentView)
    self.titlebarAppearsTransparent = true
    self.titleVisibility = .hidden
    self.isMovableByWindowBackground = false

    RegisterGeneratedPlugins(registry: flutterViewController)
    FarlinkNativePlugin.register(
      with: flutterViewController.registrar(forPlugin: "FarlinkNativePlugin"),
      mainWindow: self,
      engine: flutterViewController.engine
    )

    super.awakeFromNib()
  }
}
