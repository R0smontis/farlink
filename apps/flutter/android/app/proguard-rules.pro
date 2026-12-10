# Preserve JNI classes, callbacks, and string localization tables used by libcrossdesk_android.so
-keep class cn.crossdesk.mobile.** { *; }
-keepclassmembers class cn.crossdesk.mobile.NativeSession {
    private void onNativeEvent(int, byte[]);
    private void onNativeAudio(byte[]);
    private void onNativeVideoFrame(long, double, int, int);
    native <methods>;
}
-keepclassmembers class cn.crossdesk.mobile.R$string {
    public static int *;
}
-keep class cn.farlink.farlink_app.MainActivity { *; }
