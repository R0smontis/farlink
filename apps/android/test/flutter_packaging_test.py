"""Static regression checks for Flutter Android release packaging and JNI keeps."""

from pathlib import Path
import unittest
import xml.etree.ElementTree as ET


REPO_ROOT = Path(__file__).resolve().parents[3]
FLUTTER_ANDROID = REPO_ROOT / "apps/flutter/android/app"
ANDROID_NATIVE = REPO_ROOT / "apps/android/native"
ANDROID_JAVA = REPO_ROOT / "apps/android/app/src/main/java/cn/crossdesk/mobile"


class FlutterAndroidPackagingTest(unittest.TestCase):
    def test_release_build_disables_shrinking_and_declares_proguard_rules(self):
        gradle = (FLUTTER_ANDROID / "build.gradle.kts").read_text()
        self.assertIn("isMinifyEnabled = false", gradle)
        self.assertIn("isShrinkResources = false", gradle)
        self.assertIn('"proguard-rules.pro"', gradle)

    def test_proguard_keeps_native_session_jni_callbacks(self):
        proguard = (FLUTTER_ANDROID / "proguard-rules.pro").read_text()
        for symbol in (
            "cn.crossdesk.mobile.**",
            "onNativeEvent(int, byte[])",
            "onNativeAudio(byte[])",
            "onNativeVideoFrame(long, double, int, int)",
            "cn.crossdesk.mobile.R$string",
            "cn.farlink.farlink_app.MainActivity",
        ):
            self.assertIn(symbol, proguard)

    def test_manifest_declares_network_permissions(self):
        tree = ET.parse(FLUTTER_ANDROID / "src/main/AndroidManifest.xml")
        perms = {
            el.attrib.get("{http://schemas.android.com/apk/res/android}name")
            for el in tree.findall("uses-permission")
        }
        self.assertIn("android.permission.INTERNET", perms)
        self.assertIn("android.permission.ACCESS_NETWORK_STATE", perms)

    def test_jni_and_java_guards_handle_linkage_errors(self):
        rtc = (ANDROID_NATIVE / "rtc_bridge.cpp").read_text()
        for guard in (
            "!s->event_method || env->ExceptionCheck()",
            "!s->audio_method || env->ExceptionCheck()",
            "!s->frame_method || env->ExceptionCheck()",
            "if (stopping || !owner || !event_method",
        ):
            self.assertIn(guard, rtc)
        native_session = (ANDROID_JAVA / "NativeSession.java").read_text()
        self.assertIn("catch (Exception | LinkageError error)", native_session)
        self.assertIn("catch (LinkageError error)", native_session)


if __name__ == "__main__":
    unittest.main()
