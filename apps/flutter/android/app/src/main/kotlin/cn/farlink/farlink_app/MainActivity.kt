package cn.farlink.farlink_app

import cn.crossdesk.mobile.FarlinkMobilePlugin
import io.flutter.embedding.android.FlutterActivity
import io.flutter.embedding.engine.FlutterEngine

class MainActivity : FlutterActivity() {
    private var viewer: FarlinkMobilePlugin? = null

    override fun configureFlutterEngine(flutterEngine: FlutterEngine) {
        super.configureFlutterEngine(flutterEngine)
        viewer = (flutterEngine.plugins.get(FarlinkMobilePlugin::class.java) as? FarlinkMobilePlugin)
            ?: FarlinkMobilePlugin().also { flutterEngine.plugins.add(it) }
        viewer?.setWindowFocused(hasWindowFocus())
    }

    override fun cleanUpFlutterEngine(flutterEngine: FlutterEngine) {
        flutterEngine.plugins.remove(FarlinkMobilePlugin::class.java)
        viewer = null
        super.cleanUpFlutterEngine(flutterEngine)
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        viewer?.setWindowFocused(hasFocus)
    }

    override fun onStart() {
        super.onStart()
        viewer?.setForeground(true)
    }
    override fun onResume() {
        super.onResume()
        viewer?.setForeground(true)
        viewer?.setWindowFocused(true)
    }

    override fun onStop() {
        viewer?.setForeground(false)
        super.onStop()
    }
}
