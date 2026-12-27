package cn.crossdesk.mobile;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.app.KeyguardManager;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.media.projection.MediaProjectionConfig;
import android.media.projection.MediaProjectionManager;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.PowerManager;
import android.provider.Settings;
import android.view.WindowManager;
import android.widget.CheckBox;
import io.flutter.embedding.engine.plugins.activity.ActivityPluginBinding;
import io.flutter.plugin.common.BinaryMessenger;
import io.flutter.plugin.common.MethodCall;
import io.flutter.plugin.common.MethodChannel;
import io.flutter.plugin.common.PluginRegistry;
import java.nio.ByteBuffer;
import java.util.Map;
import java.util.concurrent.atomic.AtomicLong;
import java.util.function.BooleanSupplier;
import org.json.JSONArray;
import org.json.JSONObject;

import static cn.crossdesk.mobile.FarlinkMobilePlugin.mapOf;

/** Local consent is per connection, independent of device/account login. Main thread only. */
final class AndroidHost implements PluginRegistry.ActivityResultListener,
        PluginRegistry.RequestPermissionsResultListener, MethodChannel.MethodCallHandler {
    private static final AtomicLong NEXT = new AtomicLong();
    private final Handler main = new Handler(Looper.getMainLooper());
    private final MethodChannel channel;
    private final Context context;
    private final BooleanSupplier available;
    private ActivityPluginBinding binding;
    private NativeSession signal;
    private String id = "", lan = "", peer = "", phase = "off", error = "";
    private boolean connected, foreground = true, control, disposed;
    private long ticket;
    private int permissionRequest, captureRequest;
    private AlertDialog prompt;
    private HostTransport live;
    private final Runnable timeout = () -> stop("本次等待已超时，请重新开启被控");

    AndroidHost(Context context, BinaryMessenger messenger, BooleanSupplier available) {
        this.context = context;
        this.available = available;
        channel = new MethodChannel(messenger, "cn.farlink.app/host");
        channel.setMethodCallHandler(this);
    }

    void attach(ActivityPluginBinding next) {
        if (binding != null) {
            stop("");
            binding.removeActivityResultListener(this);
            binding.removeRequestPermissionsResultListener(this);
        }
        binding = next;
        if (next != null) {
            next.addActivityResultListener(this);
            next.addRequestPermissionsResultListener(this);
        }
    }

    void dispose() {
        disposed = true;
        channel.setMethodCallHandler(null);
        attach(null);
        signal = null;
    }

    boolean active() { return live != null; }

    void signalState(NativeSession session, String device, boolean online) {
        if (active() && signal != session) stop("信令设置已变更，本次被控已停止");
        signal = session;
        connected = online;
        id = device;
        changed();
    }

    void foreground(boolean value) {
        foreground = value;
        if (!value && (phase.equals("waiting") || phase.equals("prompt"))) stop("");
        else if (value) changed();
    }

    private boolean unlocked() {
        return binding != null && !binding.getActivity().isFinishing()
                && !binding.getActivity().isDestroyed()
                && !context.getSystemService(KeyguardManager.class).isKeyguardLocked()
                && context.getSystemService(PowerManager.class).isInteractive();
    }

    private boolean local() {
        return foreground && unlocked() && binding.getActivity().hasWindowFocus();
    }

    private Map<String, Object> status() {
        return mapOf("enabled", active(), "phase", phase, "inputAvailable", HostInputService.available(),
                "deviceId", id, "signalConnected", connected, "lanEndpoint", lan, "peer", peer,
                "error", error);
    }

    private void changed() {
        if (!disposed) channel.invokeMethod("changed", status());
    }

    @Override public void onMethodCall(MethodCall call, MethodChannel.Result reply) {
        switch (call.method) {
            case "status": break;
            case "enable":
                if (active()) break;
                if (!local() || !available.getAsBoolean()) {
                    error = "请先结束其他连接，并在前台开启本次被控";
                    break;
                }
                error = "";
                phase = "waiting";
                long current = ticket = NEXT.incrementAndGet();
                live = new HostTransport(context, Build.MODEL, signal,
                        event -> { if (ticket == current) update(event); },
                        () -> { if (ticket == current) stop("被控连接不可用，请检查网络后重试"); });
                main.postDelayed(timeout, 10 * 60_000);
                break;
            case "stop": stop("", true); break;
            case "credential":
                if (local() && phase.equals("waiting") && call.argument("lan") instanceof Boolean isLan) {
                    HostTransport owner = live;
                    owner.credential(isLan, value -> reply.success(live == owner && local()
                            && phase.equals("waiting") ? value : null));
                } else reply.success(null);
                return;
            case "inputSettings":
                if (local() && (!active() || phase.equals("waiting"))) {
                    if (active()) stop("");
                    try {
                        binding.getActivity().startActivity(new Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS));
                    } catch (RuntimeException e) {
                        error = "请在系统辅助功能设置中启用 Farlink 远程操作";
                    }
                }
                break;
            default: reply.notImplemented(); return;
        }
        reply.success(status());
    }

    private void update(JSONObject event) {
        if (event.has("end")) {
            stop(switch (event.optString("end")) {
                case "closed" -> "";
                case "handshake" -> "未收到远控请求，连接已关闭";
                case "encoder" -> "无法发送共享画面";
                default -> "本次被控已断开";
            });
            return;
        }
        if (event.has("lan")) lan = event.optString("lan");
        if (event.has("peer")) {
            if (!phase.equals("waiting") || !local()) { stop(""); return; }
            peer = event.optString("peer");
            phase = "prompt";
            main.removeCallbacks(timeout);
            main.postDelayed(timeout, 60_000);
            ask(event.optBoolean("watch"));
        }
        if (event.has("control")) {
            main.removeCallbacks(timeout);
            control = control && event.optBoolean("control") && HostInputService.available();
            if (control && !HostInputService.begin(ticket)) {
                control = false;
                live.setControl(false);
            }
            if (!control) HostInputService.end(ticket);
            phase = control ? "controlling" : "viewing";
        }
        if (event.has("lan") || event.has("peer") || event.has("control")) changed();
        JSONArray inputs = event.optJSONArray("input");
        if (!control || inputs == null || !phase.equals("controlling")) return;
        if (!unlocked()) { stop("", true); return; }
        if (!HostInputService.available()) {
            control = false;
            live.setControl(false);
            phase = "viewing";
            changed();
            return;
        }
        for (int i = 0; i < inputs.length(); i++) {
            JSONArray e = inputs.optJSONArray(i);
            if (e == null || e.length() != 4) continue;
            int flag = e.optInt(0), value = e.optInt(3);
            if (flag < 0) HostInputService.key(ticket, value, flag == -1);
            else HostInputService.mouse(ticket, flag, (float)e.optDouble(1),
                    (float)e.optDouble(2), value, flag == 8);
        }
    }

    private void ask(boolean watch) {
        Activity activity = binding.getActivity();
        long current = ticket;
        CheckBox allow = new CheckBox(activity);
        allow.setText("允许对方操作本机（仅限本次）");
        allow.setFilterTouchesWhenObscured(true);
        AlertDialog.Builder builder = new AlertDialog.Builder(activity)
                .setTitle("允许对方观看本机屏幕？")
                .setMessage("连接方  " + peer + "\n对方将看到屏幕上的内容和通知。请只向可信任的人共享，随时可从通知栏停止。")
                .setNegativeButton("拒绝", (d, which) -> stop(""))
                .setPositiveButton("继续", (d, which) -> {
                    if (ticket != current || !phase.equals("prompt")) return;
                    prompt = null;
                    if (!foreground || !unlocked()) { stop(""); return; }
                    phase = "authorizing";
                    control = !watch && allow.isChecked() && HostInputService.available();
                    changed();
                    authorize();
                }).setOnCancelListener(d -> { if (ticket == current) stop(""); });
        if (!watch && HostInputService.available()) builder.setView(allow);
        prompt = builder.create();
        prompt.setCanceledOnTouchOutside(false);
        prompt.getWindow().addFlags(WindowManager.LayoutParams.FLAG_SECURE);
        prompt.show();
        prompt.getButton(AlertDialog.BUTTON_POSITIVE).setFilterTouchesWhenObscured(true);
    }

    private void authorize() {
        // A stale activity result must not fulfill a different invitation.
        int request = 0x5000 + (int)(ticket & 0xfff);
        try {
            Activity activity = binding.getActivity();
            if (Build.VERSION.SDK_INT >= 33 && activity.checkSelfPermission(
                    Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
                permissionRequest = request;
                activity.requestPermissions(new String[]{Manifest.permission.POST_NOTIFICATIONS}, request);
                return;
            }
            MediaProjectionManager manager = activity.getSystemService(MediaProjectionManager.class);
            Intent intent = Build.VERSION.SDK_INT >= 34
                    ? manager.createScreenCaptureIntent(MediaProjectionConfig.createConfigForDefaultDisplay())
                    : manager.createScreenCaptureIntent();
            captureRequest = request;
            activity.startActivityForResult(intent, request);
        } catch (RuntimeException e) { stop("系统无法请求屏幕共享授权"); }
    }

    @Override public boolean onRequestPermissionsResult(int request, String[] permissions, int[] results) {
        if (request == 0 || request != permissionRequest) return false;
        permissionRequest = 0;
        if (results.length == 1 && results[0] == PackageManager.PERMISSION_GRANTED && unlocked()) authorize();
        else stop("需要通知权限以显示停止共享按钮");
        return true;
    }

    @Override public boolean onActivityResult(int request, int resultCode, Intent data) {
        if (request == 0 || request != captureRequest) return false;
        captureRequest = 0;
        if (resultCode != Activity.RESULT_OK || data == null || !unlocked()) {
            stop("未授权屏幕共享");
            return true;
        }
        HostTransport owner = live;
        owner.setControl(control);
        HostProjectionService.start(context, resultCode, data, ticket, new HostProjectionService.Listener() {
            @Override public void onFrame(long target, ByteBuffer rgba, int w, int h, int stride) {
                owner.frame(rgba, w, h, stride);
            }
            @Override public void onStopped(long target, String reason) {
                if (ticket != target || live != owner) return;
                switch (reason) {
                    case "notification_stop", "stopped", "screen_locked", "projection_stopped" ->
                            stop("", true);
                    case "notifications_disabled" -> stop("请允许 Farlink 显示共享屏幕通知");
                    default -> stop("屏幕共享已停止，请确认共享整个屏幕后重试");
                }
            }
        });
        return true;
    }

    void stop(String reason) {
        stop(reason, false);
    }

    private void stop(String reason, boolean localStop) {
        if (!active()) return;
        main.removeCallbacks(timeout);
        long previous = ticket;
        ticket = 0;
        control = false;
        captureRequest = permissionRequest = 0;
        phase = "off";
        peer = lan = "";
        error = reason;
        HostInputService.end(previous);
        live.close(localStop);
        live = null;
        HostProjectionService.stop(previous);
        if (prompt != null) {
            prompt.dismiss();
            prompt = null;
        }
        changed();
    }
}
