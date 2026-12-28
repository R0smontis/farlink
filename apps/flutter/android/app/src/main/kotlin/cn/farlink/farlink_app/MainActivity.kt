package cn.farlink.farlink_app

import android.graphics.Color
import android.os.Build
import android.os.Bundle
import android.view.WindowManager
import androidx.core.view.WindowCompat
import cn.crossdesk.mobile.FarlinkMobilePlugin
import io.flutter.embedding.android.FlutterActivity
import io.flutter.embedding.engine.FlutterEngine

class MainActivity : FlutterActivity() {
    private var viewer: FarlinkMobilePlugin? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        WindowCompat.setDecorFitsSystemWindows(window, false)
        window.addFlags(WindowManager.LayoutParams.FLAG_DRAWS_SYSTEM_BAR_BACKGROUNDS)
        @Suppress("DEPRECATION")
        window.statusBarColor = Color.TRANSPARENT
        @Suppress("DEPRECATION")
        window.navigationBarColor = Color.TRANSPARENT
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            window.isStatusBarContrastEnforced = false
            window.isNavigationBarContrastEnforced = false
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            window.attributes = window.attributes.apply {
                layoutInDisplayCutoutMode =
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
            }
        }
    }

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

    override fun dispatchKeyEvent(event: android.view.KeyEvent): Boolean =
        viewer?.dispatchGamepadKey(event) == true || super.dispatchKeyEvent(event)

    override fun dispatchGenericMotionEvent(event: android.view.MotionEvent): Boolean =
        viewer?.dispatchGamepadMotion(event) == true || super.dispatchGenericMotionEvent(event)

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
