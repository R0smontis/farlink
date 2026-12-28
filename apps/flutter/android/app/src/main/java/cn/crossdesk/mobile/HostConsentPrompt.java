package cn.crossdesk.mobile;

import android.app.Activity;
import android.view.View;
import android.view.Window;
import android.view.WindowManager;
import io.flutter.plugin.common.BinaryMessenger;
import io.flutter.plugin.common.MethodChannel;
import java.util.Map;
import java.util.function.Consumer;

/** The Flutter alert is drawn inside the activity, so protect that window for
 * the whole transition and leave any existing window protection intact. */
final class HostConsentPrompt {
    private final MethodChannel channel;
    private long sequence;
    private Window window;
    private boolean wasSecure, wasFiltered, closing;

    HostConsentPrompt(BinaryMessenger messenger) {
        channel = new MethodChannel(messenger, "cn.farlink.app/host-consent");
    }

    boolean showing() { return window != null; }

    void show(Activity activity, Map<String, Object> arguments, Consumer<String> answer) {
        if (showing()) { answer.accept("cancel"); return; }
        long token = ++sequence;
        window = activity.getWindow();
        View decor = window.getDecorView();
        wasSecure = (window.getAttributes().flags & WindowManager.LayoutParams.FLAG_SECURE) != 0;
        wasFiltered = decor.getFilterTouchesWhenObscured();
        window.addFlags(WindowManager.LayoutParams.FLAG_SECURE);
        decor.setFilterTouchesWhenObscured(true);
        arguments.put("token", token);
        channel.invokeMethod("show", arguments, new MethodChannel.Result() {
            @Override public void success(Object result) {
                if (sequence != token || window == null) return;
                boolean accept = !closing && result instanceof String;
                restore();
                if (accept) answer.accept((String)result);
                else answer.accept("cancel");
            }
            @Override public void error(String code, String message, Object details) { success(null); }
            @Override public void notImplemented() { success(null); }
        });
    }

    void dismiss() {
        if (!showing() || closing) return;
        closing = true;
        channel.invokeMethod("dismiss", FarlinkMobilePlugin.mapOf("token", sequence));
    }

    void detach() {
        dismiss();
        if (showing()) restore();
    }

    private void restore() {
        if (!wasSecure) window.clearFlags(WindowManager.LayoutParams.FLAG_SECURE);
        window.getDecorView().setFilterTouchesWhenObscured(wasFiltered);
        window = null;
        closing = false;
    }
}
