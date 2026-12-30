package cn.crossdesk.mobile;

import android.Manifest;
import android.app.Activity;
import android.app.KeyguardManager;
import android.content.ComponentName;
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
    private boolean returnHome, enhanced, watchRequested;
    private boolean interrupted, suspending;
    private boolean hevc, shareAudio, audioPermissionPending, mirrorAuthorized;
    private boolean hevcFailed;
    private final Runnable inputChanged = this::inputChanged;
    private final String inputLabel;
    private long ticket;
    private int permissionRequest, captureRequest;
    private final HostConsentPrompt prompt;
    private HostTransport live;

    void announceUpdate() {
        if (live != null) live.announceUpdate();
    }
    private final Runnable timeout = () -> stop("本次等待已超时，请重新开启被控");

    AndroidHost(Context context, BinaryMessenger messenger, BooleanSupplier available) {
        this.context = context;
        this.available = available;
        inputLabel = inputServiceLabel(context);
        prompt = new HostConsentPrompt(messenger);
        HostInputService.observe(inputChanged);
        channel = new MethodChannel(messenger, "cn.farlink.app/host");
        channel.setMethodCallHandler(this);
    }

    void attach(ActivityPluginBinding next) {
        if (binding != null) {
            stop("");
            prompt.detach();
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
        HostInputService.unobserve(inputChanged);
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
        HostInputService.hostVisible(ticket, value);
        if (!value) returnHome = false;
        if (!value && interrupted) prompt.dismiss();
        if (!value && (phase.equals("waiting") || phase.equals("prompt"))) stop("");
        else if (value) changed();
    }

    void windowFocused() {
        if (!returnHome || !control || !phase.equals("controlling") || !local()) return;
        returnHome = false;
        // The host screen must stay protected, including its Stop button.
        // Leave it once, only after consent and a successfully started input service.
        try {
            binding.getActivity().startActivity(new Intent(Intent.ACTION_MAIN)
                    .addCategory(Intent.CATEGORY_HOME).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
        } catch (RuntimeException unavailable) {
            error = "请在手机上返回桌面或切换到要操作的应用";
            changed();
        }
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

    private static String inputServiceLabel(Context context) {
        PackageManager pm = context.getPackageManager();
        try {
            return pm.getServiceInfo(new ComponentName(context, HostInputService.class), 0)
                    .loadLabel(pm).toString();
        } catch (PackageManager.NameNotFoundException e) {
            return context.getApplicationInfo().loadLabel(pm).toString();
        }
    }

    // Different installations (preview and release) have independent grants.
    // A late bind updates the UI but must never upgrade an existing viewer.
    private void inputChanged() {
        if (disposed) return;
        if (control && phase.equals("controlling") && !HostInputService.active(ticket)) {
            control = returnHome = false;
            interrupted = suspending = true;
            live.setControl(false);
            phase = "viewing";
            error = "远程输入服务已中断，本次已切换到仅观看";
        }
        if (interrupted && !HostInputService.available()) prompt.dismiss();
        changed();
    }

    private boolean canResume() {
        return active() && interrupted && !suspending && !watchRequested && !control
                && phase.equals("viewing") && HostInputService.available();
    }

    private void askResume() {
        if (!local() || !canResume() || prompt.showing()) return;
        long current = ticket;
        prompt.show(binding.getActivity(), mapOf("resume", true, "peer", peer), choice -> {
            if (!choice.equals("control") || ticket != current || !local() || !canResume()) return;
            // Wait for the RTC thread's acknowledgement before starting input.
            interrupted = false;
            control = true;
            error = "";
            live.setControl(true);
            changed();
        });
    }

    private void openInputSettings() {
        Activity activity = binding.getActivity();
        if (active()) stop("");
        ComponentName component = new ComponentName(activity, HostInputService.class);
        // Some Android builds only expose the general accessibility settings.
        try {
            activity.startActivity(new Intent("android.settings.ACCESSIBILITY_DETAILS_SETTINGS")
                    .putExtra(Intent.EXTRA_COMPONENT_NAME, component.flattenToString()));
        } catch (RuntimeException unavailable) {
            try {
                activity.startActivity(new Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS));
            } catch (RuntimeException failure) {
                error = "请在系统辅助功能设置中启用「" + inputLabel + "」";
                changed();
            }
        }
    }

    private Map<String, Object> status() {
        return mapOf("hevc", hevc, "hevcFailed", hevcFailed, "audio", shareAudio,
                "enhanced", enhanced && active(), "canEnhance", Build.VERSION.SDK_INT >= 34,
                "shizukuReady", HostEnhancement.available(), "enabled", active(), "phase", phase,
                "inputAvailable", HostInputService.available(), "inputLabel", inputLabel,
                "watchRequested", watchRequested, "canResume", canResume(),
                "deviceId", id, "signalConnected", connected, "lanEndpoint", lan, "peer", peer,
                "error", error);
    }

    private void changed() {
        if (!disposed) channel.invokeMethod("changed", status());
    }

    @Override public void onMethodCall(MethodCall call, MethodChannel.Result reply) {
        switch (call.method) {
            case "status": break;
            case "enableEnhanced":
            case "enable":
                if (active()) break;
                if (!local() || !available.getAsBoolean()) {
                    error = "请先结束其他连接，并在前台开启本次被控";
                    break;
                }
                enhanced = "enableEnhanced".equals(call.method);
                if (enhanced && !HostEnhancement.available()) {
                    error = "请先启动 Shizuku 13 或更高版本，或使用普通模式";
                    break;
                }
                error = "";
                phase = "waiting";
                long current = ticket = NEXT.incrementAndGet();
                boolean preferHevc = !Boolean.FALSE.equals(call.argument("hevc"));
                hevcFailed = false;
                live = new HostTransport(context, Build.MODEL, signal, preferHevc,
                        event -> { if (ticket == current) update(event); },
                        () -> { if (ticket == current) stop("被控连接不可用，请检查网络后重试"); });
                main.postDelayed(timeout, 10 * 60_000);
                break;
            case "stop": stop("", true); break;
            case "resumeControl": askResume(); break;
            case "credential":
                if (local() && phase.equals("waiting") && call.argument("lan") instanceof Boolean isLan) {
                    HostTransport owner = live;
                    owner.credential(isLan, value -> reply.success(live == owner && local()
                            && phase.equals("waiting") ? value : null));
                } else reply.success(null);
                return;
            case "inputSettings":
                if (local() && (!active() || phase.equals("waiting"))) openInputSettings();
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
        if (event.optBoolean("watch")) {
            watchRequested = true;
            if (interrupted) {
                interrupted = suspending = false;
                prompt.dismiss();
                error = "";
            }
            control = false;
            live.setControl(false);
        }
        if (event.has("peer")) {
            if (!phase.equals("waiting") || !local()) { stop(""); return; }
            peer = event.optString("peer");
            hevc = event.optBoolean("hevc");
            phase = "prompt";
            main.removeCallbacks(timeout);
            main.postDelayed(timeout, 60_000);
            ask(watchRequested);
        }
        if (event.has("control")) {
            main.removeCallbacks(timeout);
            if (!event.optBoolean("control")) suspending = false;
            control = control && !watchRequested && event.optBoolean("control");
            if (control && !HostInputService.begin(ticket, foreground, live)) {
                control = false;
                interrupted = suspending = true;
                error = "远程输入未就绪，本次仅共享画面";
            }
            if (!control) {
                live.setControl(false);
                HostInputService.end(ticket);
            }
            phase = control ? "controlling" : "viewing";
            returnHome = control && foreground;
            windowFocused();
        }
        if (event.has("lan") || event.has("peer") || event.has("control") || event.has("watch")) changed();
        JSONArray settings = event.optJSONArray("video");
        if (settings != null && settings.length() == 5 && (phase.equals("viewing") || phase.equals("controlling")))
            HostProjectionService.settings(ticket, settings.optInt(0), settings.optInt(1), settings.optLong(2),
                    settings.optInt(3), settings.optInt(4));
        JSONArray inputs = event.optJSONArray("input");
        if (!control || inputs == null || !phase.equals("controlling")) return;
        if (!unlocked()) { stop("", true); return; }
        if (!HostInputService.active(ticket)) {
            inputChanged();
            return;
        }
        HostProjectionService.noteInput(ticket);
        for (int i = 0; i < inputs.length(); i++) {
            JSONArray e = inputs.optJSONArray(i);
            if (e == null) continue;
            if (e.length() == 3 && e.optInt(0) == -3) {
                HostInputService.text(ticket, e.optString(1, ""), e.optInt(2, -1));
                continue;
            }
            if (e.length() != 4) continue;
            int flag = e.optInt(0), value = e.optInt(3);
            if (flag < 0) HostInputService.key(ticket, value, flag == -1);
            else HostInputService.mouse(ticket, flag, (float)e.optDouble(1),
                    (float)e.optDouble(2), value, flag == 8);
        }
    }

    private void ask(boolean watch) {
        long current = ticket;
        boolean canControl = !watch && HostInputService.available();
        prompt.show(binding.getActivity(), mapOf(
                "peer", peer, "enhanced", enhanced, "watch", watch,
                "canAudio", Build.VERSION.SDK_INT >= 29,
                "canControl", canControl, "inputLabel", inputLabel), choice -> {
            if (ticket != current || !phase.equals("prompt")) return;
            if (!local()) { stop(""); return; }
            if ("settings".equals(choice) && !canControl && !watchRequested) {
                openInputSettings();
                return;
            }
            shareAudio = Build.VERSION.SDK_INT >= 29 &&
                    ("control_audio".equals(choice) || "view_audio".equals(choice));
            if (("control".equals(choice) || "control_audio".equals(choice)) && canControl && !watchRequested) {
                if (!HostInputService.available()) {
                    stop("远程输入服务已中断，请检查辅助功能后重新连接");
                    return;
                }
                control = true;
            } else if ("view".equals(choice) || "view_audio".equals(choice)) {
                control = false;
            } else {
                stop("");
                return;
            }
            phase = "authorizing";
            changed();
            authorize();
        });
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
            if (shareAudio && activity.checkSelfPermission(Manifest.permission.RECORD_AUDIO)
                    != PackageManager.PERMISSION_GRANTED) {
                audioPermissionPending = true;
                permissionRequest = request;
                activity.requestPermissions(new String[]{Manifest.permission.RECORD_AUDIO}, request);
                return;
            }
            if (enhanced && !mirrorAuthorized) {
                long current = ticket;
                HostEnhancement.request(request, granted -> main.post(() -> {
                    if (current != ticket || !phase.equals("authorizing")) return;
                    if (!granted || !unlocked()) {
                        stop("未获 Shizuku 授权，可使用普通模式");
                        return;
                    }
                    mirrorAuthorized = true;
                    authorize();
                }));
                return;
            }
            if (enhanced && !shareAudio) {
                startCapture(null);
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
        boolean granted = results.length == 1 && results[0] == PackageManager.PERMISSION_GRANTED;
        if (audioPermissionPending) {
            audioPermissionPending = false;
            if (!granted) {
                shareAudio = false;
                error = "未授权录音权限，本次仅共享画面";
            }
            if (unlocked()) authorize(); else stop("");
        } else if (granted && unlocked()) authorize();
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
        startCapture(data);
        return true;
    }

    private void startCapture(Intent data) {
        HostTransport owner = live;
        owner.setControl(control);
        HostProjectionService.Listener listener = new HostProjectionService.Listener() {
            @Override public int onEncoded(long target, ByteBuffer bytes, HostCapturePlan plan,
                    boolean enhanced, long pts, int kind, long generation) {
                return owner.encoded(bytes, plan, enhanced, pts, kind, generation);
            }
            @Override public void onAudio(byte[] frame) { owner.audio(frame); }
            @Override public void onAudioFailed() {
                main.post(() -> {
                    if (live != owner || !shareAudio) return;
                    shareAudio = false;
                    error = "无法采集设备播放声音，画面共享仍在继续";
                    changed();
                });
            }
            @Override public void onConfigured(long target, long requestId, int fps) {
                owner.configured(requestId, fps);
            }
            @Override public void onFrame(long target, ByteBuffer rgba, int w, int h, int stride) {
                owner.frame(rgba, w, h, stride);
            }
            @Override public void onStopped(long target, String reason) {
                if (ticket != target || live != owner) return;
                switch (reason) {
                    case "notification_stop", "stopped", "screen_locked", "projection_stopped" ->
                            stop("", true);
                    case "hevc_failed" -> {
                        hevcFailed = true;
                        stop("H.265 硬编不可用，已关闭优先 H.265，请重新开启被控");
                    }
                    case "enhancement_unavailable" -> stop("Shizuku 增强模式不可用，请重新授权或改用普通模式");
                    case "notifications_disabled" -> stop("请允许 Farlink 显示共享屏幕通知");
                    default -> stop("屏幕共享已停止，请确认共享整个屏幕后重试");
                }
            }
        };
        HostProjectionService.start(context, data, ticket, listener, enhanced, hevc, shareAudio);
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
        returnHome = false;
        watchRequested = false;
        interrupted = suspending = false;
        captureRequest = permissionRequest = 0;
        hevc = shareAudio = audioPermissionPending = mirrorAuthorized = false;
        phase = "off";
        peer = lan = "";
        error = reason;
        HostInputService.end(previous);
        live.close(localStop);
        live = null;
        HostProjectionService.stop(previous);
        prompt.dismiss();
        changed();
    }
}
