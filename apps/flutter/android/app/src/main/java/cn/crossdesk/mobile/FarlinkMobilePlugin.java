package cn.crossdesk.mobile;

import android.app.Activity;
import android.app.KeyguardManager;
import android.view.Surface;
import android.content.ClipData;
import android.content.ClipDescription;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Bitmap;
import android.media.MediaRouter;
import android.net.ConnectivityManager;
import android.net.Network;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.PowerManager;
import android.os.SystemClock;
import android.provider.Settings;
import android.util.AtomicFile;
import io.flutter.embedding.engine.plugins.FlutterPlugin;
import io.flutter.embedding.engine.plugins.activity.ActivityAware;
import io.flutter.embedding.engine.plugins.activity.ActivityPluginBinding;
import io.flutter.plugin.common.MethodCall;
import io.flutter.plugin.common.MethodChannel;
import io.flutter.plugin.common.StandardMessageCodec;
import io.flutter.plugin.platform.PlatformView;
import io.flutter.plugin.platform.PlatformViewFactory;
import io.flutter.view.TextureRegistry;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.UUID;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import org.json.JSONArray;
import org.json.JSONObject;

/** Flutter presentation over the production Android outgoing-session implementation. */
public final class FarlinkMobilePlugin implements FlutterPlugin, ActivityAware, MethodChannel.MethodCallHandler {
    private static final int DEFAULT_SIGNAL_PORT = 9092;
    private static final String ACCOUNT_SESSION_KEY = "mobile_account_session";
    private static final String SKIP_CLOSE_SESSION_CONFIRM = "skip_close_session_confirm";
    private static final String SAVE_PREVIEWS = "save_remote_previews";
    private static final String PREVIEW_SOURCE = "remote_preview_source";
    private static final String PREVIEW_DEVICES = "remote_preview_devices";
    private final ArrayList<Map<String, Object>> recentDevices = new ArrayList<>();
    private File previewDirectory;
    private boolean savePreviews;
    private String previewSource;
    private String deviceName;
    private long previewGeneration;
    private final Handler main = new Handler(Looper.getMainLooper());
    private final MobileFileTransfer files = new MobileFileTransfer(main, value -> emit("mobileFiles", value));
    private final ExecutorService credentials = Executors.newSingleThreadExecutor(r -> new Thread(r, "Farlink credentials"));
    private Context context;
    private TextureRegistry textures;
    private MethodChannel channel;
    private SharedPreferences preferences;
    private MobileUpdater updater;
    private SecretStore secrets;
    private NativeSession signaling;
    private AndroidHost receiver;
    private Viewer viewer;
    private Probe probe;
    private long lastProbeAttempt;
    private String host = "", deviceId = "", signalStatus = "closed", caCertPath = "", trustedCertFingerprint = "";
    private int port = DEFAULT_SIGNAL_PORT;
    private long signalGeneration, lastAttempt;
    private final ForegroundSignal recovery = new ForegroundSignal();
    private ConnectivityManager.NetworkCallback networks;
    private boolean signalRejected;
    private final Runnable recoverOnMain = () -> recoverSignal(false);
    private boolean started, foreground = true, focused = true;

    private Activity activity;
    @Override public void onAttachedToActivity(ActivityPluginBinding binding) {
        activity = binding.getActivity();
        files.attach(binding);
        receiver.attach(binding);
    }
    @Override public void onReattachedToActivityForConfigChanges(ActivityPluginBinding binding) { onAttachedToActivity(binding); }
    @Override public void onDetachedFromActivityForConfigChanges() { onDetachedFromActivity(); }
    @Override public void onDetachedFromActivity() { activity = null; files.attach(null); receiver.attach(null); }

    @Override public void onAttachedToEngine(FlutterPluginBinding binding) {
        context = binding.getApplicationContext();
        receiver = new AndroidHost(context, binding.getBinaryMessenger(),
                () -> started && viewer == null && probe == null);
        textures = binding.getTextureRegistry();
        binding.getPlatformViewRegistry().registerViewFactory("cn.farlink.app/hdr",
                new PlatformViewFactory(StandardMessageCodec.INSTANCE) {
                    @Override public PlatformView create(Context context, int id, Object args) {
                        Viewer v = viewer;
                        boolean live = v != null && v.hdr.requested() && v.producer != null &&
                                args instanceof Number texture && texture.longValue() == v.producer.id();
                        return new AndroidHdrView(context, activity, live ? v : null);
                    }
                });
        preferences = context.getSharedPreferences("settings", Context.MODE_PRIVATE);
        previewDirectory = new File(context.getNoBackupFilesDir(), "RecentConnectionThumbnails");
        loadPreviews();
        secrets = new SecretStore(context);
        L10n.initialize(context);
        channel = new MethodChannel(binding.getBinaryMessenger(), "cn.farlink.app/native");
        updater = new MobileUpdater(context, main, progress -> {
            if ("installing".equals(progress.get("status")) && receiver != null) receiver.announceUpdate();
            emit("mobileUpdateProgress", progress);
        });
        channel.setMethodCallHandler(this);
    }

    @Override public void onDetachedFromEngine(FlutterPluginBinding binding) {
        stop();
        receiver.dispose();
        updater.close();
        channel.setMethodCallHandler(null);
        channel = null;
        textures = null;
        credentials.shutdown();
        context = null;
    }

    @Override public void onMethodCall(MethodCall call, MethodChannel.Result result) {
        try {
            switch (call.method) {
                case "mobileStart":
                    System.loadLibrary("crossdesk_android");
                    if (!started) {
                        host = preferences.getString("host", "");
                        port = host.isEmpty() ? DEFAULT_SIGNAL_PORT : preferences.getInt("port", DEFAULT_SIGNAL_PORT);
                        if (port < 1 || port > 65535) port = DEFAULT_SIGNAL_PORT;
                        caCertPath = preferences.getString("caCertPath", "");
                        refreshTrustedFingerprint();
                        started = true;
                        observeNetwork();
                    }
                    deviceName = getDeviceName();
                    result.success(mobileLocalState());
                    // A repeated startup request must not reclassify an online
                    // identity while Android is still delivering network events.
                    if (!recovery.waiting() && !signalRejected) ensureSignaling();
                    else if (signaling == null && !signalRejected) publishSignal("closed", deviceId);
                    break;
                case "mobileLocalState":
                case "mobileRefreshDevices": {
                    Map<String, Object> state = mobileLocalState();
                    if (channel != null) {
                        emit("mobilePreviewState", previewState(mobileSettings()));
                    }
                    result.success(state);
                    break;
                }
                case "mobileSettings":
                    result.success(mobileSettings());
                    break;
                case "mobileCheckUpdate": {
                    Map<?, ?> args = call.arguments == null ? java.util.Collections.emptyMap() : arguments(call);
                    updater.check(optionalString(args, "channel"), result::success);
                    break;
                }
                case "mobileDownloadAndInstallUpdate": {
                    Map<?, ?> args = arguments(call);
                    result.success(updater.download(string(args, "downloadUrl"), optionalString(args, "checksumUrl"),
                            string(args, "fileName"), optionalString(args, "expectedSha256")));
                    break;
                }
                case "mobileCancelUpdateDownload":
                    result.success(updater.cancel());
                    break;
                case "mobileInstallPendingUpdate":
                    result.success(updater.installPending());
                    break;
                case "getDeviceName":
                    deviceName = getDeviceName();
                    result.success(deviceName);
                    break;
                case "setSkipCloseSessionConfirm": {
                    boolean enabled = bool(arguments(call), "enabled");
                    result.success(preferences.edit().putBoolean(SKIP_CLOSE_SESSION_CONFIRM, enabled).commit());
                    break;
                }
                case "setSaveRemotePreviews": {
                    boolean enabled = bool(arguments(call), "enabled");
                    if (!preferences.edit().putBoolean(SAVE_PREVIEWS, enabled).commit()) {
                        result.success(false);
                        break;
                    }
                    savePreviews = enabled;
                    ++previewGeneration;
                    if (viewer != null) viewer.refreshPreview();
                    if (!enabled) {
                        for (Map<String, Object> record : recentDevices) {
                            record.remove("file");
                            record.remove("wallpaper_file");
                            record.remove("screenshot_file");
                        }
                        persistDevices();
                        // This serial queue runs after any in-flight JPEG writer.
                        credentials.execute(() -> {
                            boolean cleared = clearPreviewFiles();
                            main.post(() -> result.success(cleared));
                        });
                    } else result.success(true);
                    publishPreviews();
                    break;
                }
                case "setRemotePreviewSource": {
                    String source = string(arguments(call), "source");
                    if ((!source.equals("wallpaper") && !source.equals("screenshot")) ||
                            !preferences.edit().putString(PREVIEW_SOURCE, source).commit()) {
                        result.success(false);
                        break;
                    }
                    previewSource = source;
                    ++previewGeneration;
                    if (viewer != null) viewer.refreshPreview();
                    publishPreviews();
                    result.success(true);
                    break;
                }
                case "disconnectDeviceControls": {
                    requireStarted();
                    result.success(signaling != null && interactive() && signaling.identityOnline(deviceId)
                            && signaling.disconnectDeviceControls(new JSONObject(arguments(call))));
                    break;
                }
                case "mobileResumeSignal": {
                    requireStarted();
                    if (host.isEmpty() || receiver.active()) {
                        result.success(false);
                        break;
                    }
                    recoverSignal(true);
                    result.success(true);
                    break;
                }
                case "mobileConfigure": {
                    requireStarted();
                    Map<?, ?> args = arguments(call);
                    String nextHost = string(args, "host").trim();
                    int nextPort = nextHost.isEmpty() ? DEFAULT_SIGNAL_PORT : integer(args, "port", 1, 65535);
                    if (nextHost.getBytes(StandardCharsets.UTF_8).length > 255 || nextHost.contains("@") ||
                            nextHost.chars().anyMatch(ch -> ch <= 32 || ch == 127))
                        throw new IllegalArgumentException("Invalid signaling address");
                    String nextCaPath = args.containsKey("caCertPath") ? string(args, "caCertPath") : "";
                    configure(nextHost, nextPort, nextCaPath, result);
                    break;
                }
                case "mobileInspectServerCert": {
                    Map<?, ?> args = arguments(call);
                    String inspectHost = string(args, "host").trim();
                    int inspectPort = integer(args, "port", 1, 65535);
                    String path = args.containsKey("caCertPath") ? string(args, "caCertPath")
                            : certificatePath(inspectHost, inspectPort);
                    Context app = context;
                    credentials.execute(() -> {
                        try {
                            String inspection = NativeSession.inspectServerCertificate(app, inspectHost, inspectPort, path);
                            main.post(() -> result.success(inspection));
                        } catch (Exception | LinkageError error) {
                            main.post(() -> result.error("certificate_inspection", "Certificate inspection unavailable", null));
                        }
                    });
                    break;
                }
                case "mobileTrustServerCert": {
                    requireStarted();
                    Map<?, ?> args = arguments(call);
                    String trustedHost = string(args, "host").trim();
                    int trustedPort = integer(args, "port", 1, 65535);
                    try {
                        String path = NativeSession.saveTrustedCert(context, trustedHost, trustedPort,
                                string(args, "sha256_fingerprint"), string(args, "pem"));
                        String fingerprint = NativeSession.trustedCertFingerprint(path);
                        configure(trustedHost, trustedPort, "", new MethodChannel.Result() {
                            @Override public void success(Object ignored) {
                                result.success(mapOf("ok", true, "trustedCertFingerprint", fingerprint));
                            }
                            @Override public void error(String code, String message, Object details) { result.error(code, message, details); }
                            @Override public void notImplemented() { result.notImplemented(); }
                        });
                    } catch (Exception error) {
                        result.error("certificate_trust", error.getMessage(), null);
                    }
                    break;
                }
                case "mobileClearTrustedServerCert": {
                    requireStarted();
                    try {
                        if (!host.isEmpty()) NativeSession.clearTrustedCert(context, host, port);
                        configure(host, port, "", result);
                    } catch (Exception error) {
                        result.error("certificate_trust", error.getMessage(), null);
                    }
                    break;
                }
                case "mobileSignAccountBind": {
                    try {
                        Map<?, ?> args = arguments(call);
                        String username = string(args, "username");
                        String bindDeviceId = string(args, "deviceId");
                        Object value = args.get("timestamp");
                        if (!(value instanceof Integer || value instanceof Long))
                            throw new IllegalArgumentException("Invalid account binding arguments");
                        long timestamp = ((Number)value).longValue();
                        Context app = context;
                        credentials.execute(() -> {
                            Map<String, Object> response;
                            try {
                                JSONObject proof = NativeSession.signAccountBind(app, username, bindDeviceId, timestamp);
                                response = mapOf("ok", true, "device_id", proof.getString("device_id"),
                                        "public_key", proof.getString("public_key"), "timestamp", proof.getLong("timestamp"),
                                        "signature", proof.getString("signature"));
                            } catch (Exception | LinkageError error) {
                                response = mapOf("ok", false, "error", "signing_unavailable");
                            }
                            Map<String, Object> completed = response;
                            main.post(() -> result.success(completed));
                        });
                    } catch (IllegalArgumentException error) {
                        result.success(mapOf("ok", false, "error", "invalid_arguments"));
                    }
                    break;
                }
                case "mobileLoadAccountSession": {
                    SecretStore store = secrets;
                    if (store == null) {
                        result.success(null);
                        break;
                    }
                    credentials.execute(() -> {
                        String raw = null;
                        try {
                            String stored = store.get(ACCOUNT_SESSION_KEY);
                            if (stored != null && !stored.isEmpty()) raw = stored;
                        } catch (Exception ignored) {
                            raw = null;
                        }
                        String completed = raw;
                        main.post(() -> result.success(completed));
                    });
                    break;
                }
                case "mobileSaveAccountSession": {
                    Map<?, ?> args = arguments(call);
                    String json = string(args, "json");
                    SecretStore store = secrets;
                    if (store == null) {
                        result.success(false);
                        break;
                    }
                    credentials.execute(() -> {
                        boolean saved;
                        try {
                            if (json.isEmpty()) store.remove(ACCOUNT_SESSION_KEY);
                            else store.put(ACCOUNT_SESSION_KEY, json);
                            saved = true;
                        } catch (Exception ignored) {
                            saved = false;
                        }
                        boolean completed = saved;
                        main.post(() -> result.success(completed));
                    });
                    break;
                }
                case "mobileClearAccountSession": {
                    SecretStore store = secrets;
                    if (store == null) {
                        result.success(false);
                        break;
                    }
                    credentials.execute(() -> {
                        store.remove(ACCOUNT_SESSION_KEY);
                        main.post(() -> result.success(true));
                    });
                    break;
                }
                case "mobileConnect":
                    requireStarted();
                    connect(arguments(call), result);
                    break;
                case "mobileUpdateFrame": {
                    long attempt = whole(arguments(call), "attempt", 1, Long.MAX_VALUE);
                    if (viewer == null || viewer.attempt != attempt || !viewer.takeUpdateFrame(result))
                        result.success(null);
                    break;
                }
                case "mobileDisconnect": {
                    long attempt = whole(arguments(call), "attempt", 1, Long.MAX_VALUE);
                    if (viewer != null && viewer.attempt == attempt) viewer.finish("closed", "cancelled", false);
                    lastAttempt = Math.max(lastAttempt, attempt);
                    result.success(null);
                    break;
                }
                case "mobileProbeConnect":
                    requireStarted();
                    probeConnect(arguments(call), result);
                    break;
                case "mobileProbeDisconnect": {
                    long attempt = whole(arguments(call), "attempt", 1, Long.MAX_VALUE);
                    if (probe != null && probe.attempt == attempt) probe.close();
                    lastProbeAttempt = Math.max(lastProbeAttempt, attempt);
                    result.success(null);
                    break;
                }
                case "mobileProbeCommand": {
                    Map<?, ?> args = arguments(call);
                    long attempt = whole(args, "attempt", 1, Long.MAX_VALUE);
                    if (probe == null || probe.attempt != attempt) result.success(false);
                    else probe.command(string(args, "action"), args, result);
                    break;
                }
                case "mobileStop":
                    stop();
                    result.success(null);
                    break;
                case "mobileCommand": {
                    Map<?, ?> args = arguments(call);
                    long attempt = whole(args, "attempt", 1, Long.MAX_VALUE);
                    if (viewer == null || viewer.attempt != attempt) result.success(false);
                    else viewer.command(string(args, "action"), args, result);
                    break;
                }
                default:
                    result.notImplemented();
            }
        } catch (IllegalArgumentException error) {
            result.error("invalid_arguments", error.getMessage(), null);
        } catch (IllegalStateException error) {
            result.error("native_state", "The Android viewer is not ready", null);
        } catch (LinkageError error) {
            result.error("native_unavailable", "The arm64 Android RTC library could not be loaded", null);
        }
    }

    private static String cleanName(String raw) {
        String name = raw == null ? "" : raw.trim();
        return "localhost".equalsIgnoreCase(name) || Build.UNKNOWN.equalsIgnoreCase(name) ? "" : name;
    }

    private String getDeviceName() {
        var resolver = context.getContentResolver();
        try {
            String global = cleanName(Settings.Global.getString(resolver, Settings.Global.DEVICE_NAME));
            if (!global.isEmpty()) return global;
        } catch (SecurityException restricted) {
            // Some device policies restrict access to global settings.
        }
        try {
            String bluetooth = cleanName(Settings.Secure.getString(resolver, "bluetooth_name"));
            if (!bluetooth.isEmpty()) return bluetooth;
        } catch (SecurityException restricted) {
            // The Bluetooth name is private on some Android versions.
        }
        String manufacturer = cleanName(Build.MANUFACTURER);
        String model = cleanName(Build.MODEL);
        if (model.isEmpty()) return manufacturer.isEmpty() ? "Android" : manufacturer;
        if (model.regionMatches(true, 0, manufacturer, 0, manufacturer.length())) return model;
        return manufacturer + " " + model;
    }

    private void loadPreviews() {
        savePreviews = preferences.getBoolean(SAVE_PREVIEWS, true);
        previewSource = "screenshot".equals(preferences.getString(PREVIEW_SOURCE, "wallpaper"))
                ? "screenshot" : "wallpaper";
        recentDevices.clear();
        try {
            JSONArray records = new JSONArray(preferences.getString(PREVIEW_DEVICES, "[]"));
            for (int i = 0; i < records.length(); ++i) {
                JSONObject item = records.optJSONObject(i);
                if (item == null || item.optString("id").isEmpty()) continue;
                Map<String, Object> device = new HashMap<>();
                for (var fields = item.keys(); fields.hasNext();) {
                    String key = fields.next();
                    device.put(key, item.opt(key));
                }
                recentDevices.add(device);
            }
        } catch (org.json.JSONException invalidIndex) {
            preferences.edit().remove(PREVIEW_DEVICES).apply();
        }
        if (!savePreviews) credentials.execute(this::clearPreviewFiles);
    }

    private boolean clearPreviewFiles() {
        File[] files = previewDirectory.listFiles();
        if (files == null) return !previewDirectory.exists();
        boolean ok = true;
        for (File file : files) if (!file.delete() && file.exists()) ok = false;
        return ok;
    }

    private String previewScope() {
        return host.toLowerCase(java.util.Locale.ROOT) + ":" + port;
    }

    private File previewFile(Object value) {
        if (!(value instanceof String name) || !name.endsWith(".jpg") || name.contains("/")) return null;
        return new File(previewDirectory, name);
    }

    private Map<String, Object> mobileSettings() {
        int preset = RemoteVideoSettings.savedPreset(preferences);
        int fps = RemoteVideoSettings.savedFps(preferences);
        return mapOf(SAVE_PREVIEWS, savePreviews, PREVIEW_SOURCE, previewSource,
                SKIP_CLOSE_SESSION_CONFIRM, preferences.getBoolean(SKIP_CLOSE_SESSION_CONFIRM, false),
                "device_name", deviceName, "qualityPreset", preset, "targetFps", fps,
                RemoteVideoSettings.PRESET_KEY, preset, RemoteVideoSettings.FPS_KEY, fps);
    }

    private Map<String, Object> mobileLocalState() {
        Map<String, Object> settings = mobileSettings();
        Map<String, Object> state = previewState(settings);
        state.put("app_version", BuildConfig.RELEASE_VERSION);
        state.put("qualityPreset", settings.get("qualityPreset"));
        state.put("targetFps", settings.get("targetFps"));
        state.put("uiPreferencesDirectory", context.getNoBackupFilesDir().getAbsolutePath());
        state.put("host", host);
        state.put("port", port);
        state.put("trustedCertFingerprint", trustedCertFingerprint);
        return state;
    }

    private Map<String, Object> previewState(Map<String, Object> settings) {
        ArrayList<Map<String, Object>> devices = new ArrayList<>();
        String scope = previewScope();
        for (Map<String, Object> record : recentDevices) {
            if (!Boolean.TRUE.equals(record.get("lan")) && !scope.equals(record.get("scope"))) continue;
            Map<String, Object> entry = new HashMap<>(record);
            entry.remove("scope");
            // Legacy JPEGs have no source information. Never assume one is wallpaper.
            File file = previewFile(record.get(previewSource + "_file"));
            entry.remove("file");
            entry.remove("wallpaper_file");
            entry.remove("screenshot_file");
            entry.put("thumbnail_path", savePreviews && file != null && file.isFile() ? file.getAbsolutePath() : "");
            devices.add(entry);
        }
        return mapOf("settings", settings, "devices", devices);
    }

    private void persistDevices() {
        preferences.edit().putString(PREVIEW_DEVICES, new JSONArray(recentDevices).toString()).apply();
    }

    private void publishPreviews() {
        if (started && channel != null) emit("mobilePreviewState", previewState(mobileSettings()));
    }

    private String certificatePath(String server, int serverPort) {
        if (server.equalsIgnoreCase(host) && serverPort == port && !caCertPath.isEmpty()) return caCertPath;
        if (server.isEmpty()) return "";
        File trusted = NativeSession.trustedCertFile(context, server, serverPort);
        return trusted.isFile() ? trusted.getAbsolutePath() : "";
    }

    private void refreshTrustedFingerprint() {
        try { trustedCertFingerprint = NativeSession.trustedCertFingerprint(certificatePath(host, port)); }
        catch (Exception error) { throw new IllegalArgumentException("Could not read trusted server certificate", error); }
    }

    private void configure(String nextHost, int nextPort, String nextCaPath, MethodChannel.Result result) {
        if (nextCaPath.indexOf('\0') >= 0) throw new IllegalArgumentException("Invalid CA certificate path");
        String fingerprint = "";
        try {
            File trusted = nextHost.isEmpty() ? null : NativeSession.trustedCertFile(context, nextHost, nextPort);
            String path = !nextCaPath.isEmpty() ? nextCaPath : trusted != null && trusted.isFile() ? trusted.getAbsolutePath() : "";
            fingerprint = NativeSession.trustedCertFingerprint(path);
        } catch (Exception error) { throw new IllegalArgumentException("Could not read trusted server certificate", error); }
        if (!preferences.edit().putString("host", nextHost).putInt("port", nextPort).putString("caCertPath", nextCaPath).commit()) {
            result.error("settings_store", "Could not save signaling settings", null);
            return;
        }
        if (viewer != null && !viewer.direct) viewer.finish("disconnected", "configuration_changed", false);
        stopSignaling();
        host = nextHost;
        port = nextPort;
        caCertPath = nextCaPath;
        trustedCertFingerprint = fingerprint;
        result.success(true);
        publishPreviews();
        ensureSignaling();
    }

    private void requireStarted() {
        if (!started) throw new IllegalStateException("mobileStart is required");
    }

    public boolean dispatchGamepadKey(android.view.KeyEvent event) {
        return viewer != null && viewer.pads.key(event);
    }
    public boolean dispatchGamepadMotion(android.view.MotionEvent event) {
        return viewer != null && viewer.pads.motion(event);
    }
    public void setWindowFocused(boolean value) {
        focused = value;
        if (viewer != null) viewer.syncGamepads();
        if (value && receiver != null) receiver.windowFocused();
        if (viewer == null) return;
        if (!value) viewer.releaseInput();
        viewer.updateClipboardMonitor();
    }

    // This is a connectivity hint, not a server reconfiguration. In
    // particular, neither an incoming session nor an established viewer is
    // torn down just because Android delivered another onResume.
    private void observeNetwork() {
        if (networks != null) return;
        ConnectivityManager manager = context.getSystemService(ConnectivityManager.class);
        if (manager == null) return;
        networks = new ConnectivityManager.NetworkCallback() {
            @Override public void onAvailable(Network network) {
                if (this == networks && recovery.available(network)) networkChanged("available");
            }
            @Override public void onLinkPropertiesChanged(Network network, android.net.LinkProperties properties) {
                // A new address/prefix can arrive after onAvailable, including
                // on an existing default network. Do not restart active media.
                if (this == networks) refreshIceInterfaces();
            }
            @Override public void onLost(Network network) {
                if (this == networks && recovery.lost(network)) networkChanged("lost");
            }
            @Override public void onBlockedStatusChanged(Network network, boolean blocked) {
                if (this == networks && recovery.blocked(network, blocked))
                    networkChanged(blocked ? "blocked" : "unblocked");
            }
        };
        try {
            manager.registerDefaultNetworkCallback(networks, main);
            // Callbacks are delivered on the main looper after this method.
            // There is no initial onLost if the device starts offline.
            if (manager.getActiveNetwork() == null) recovery.initiallyOffline();
        } catch (RuntimeException unavailable) {
            // Per-UID callback quotas and OEM restrictions must not prevent
            // explicit connect or foreground recovery on API 26+.
            if (networks != null) {
                try { manager.unregisterNetworkCallback(networks); }
                catch (RuntimeException ignored) { }
            }
            networks = null;
            recovery.reset();
        }
    }

    private void refreshIceInterfaces() {
        if (started && !credentials.isShutdown()) {
            credentials.execute(() -> NativeSession.refreshLocalInterfaces(context));
        }
    }

    private void networkChanged(String state) {
        refreshIceInterfaces();
        android.util.Log.i("FarlinkSignal", "default_network=" + state + " foreground=" + foreground);
        scheduleRecovery();
    }

    private void scheduleRecovery() {
        main.removeCallbacks(recoverOnMain);
        if (!foreground || !started) return;
        // Allow the blocked-status callback for a new default network to
        // follow onAvailable. Do not require Internet validation for LAN.
        main.postDelayed(recoverOnMain, 80);
    }

    private void joinWaitingSessions() {
        if (!started || !foreground || receiver.active()) return;
        boolean online = signalStatus.equals("connected") && signaling != null &&
                signaling.identityOnline(deviceId);
        if (viewer != null && viewer.session != null) {
            if (ForegroundSignal.canJoin(viewer.ready, viewer.direct, viewer.joining, recovery.waiting(), online))
                viewer.join();
            else viewer.waitForIdentity();
        }
        if (probe != null && probe.session != null &&
                ForegroundSignal.canJoin(probe.ready, probe.direct, probe.joining, recovery.waiting(), online))
            probe.join();
    }

    private void recoverSignal(boolean explicit) {
        if (!ForegroundSignal.canResumeIdentity(started, foreground, !host.isEmpty(),
                receiver.active(), signalRejected, explicit)) return;
        if (recovery.waiting()) {
            if (viewer != null) viewer.waitForIdentity();
            return;
        }
        boolean hint = recovery.takeHint(SystemClock.elapsedRealtime());
        if (signaling == null || signaling.isClosed()) {
            ensureSignaling();
        } else if (hint) {
            signaling.resumeSignal();
        }
        if (hint) {
            if (viewer != null && !viewer.direct && viewer.joining && !viewer.ready &&
                    viewer.session != null) viewer.session.resumeSignal();
            if (probe != null && !probe.direct && probe.joining && !probe.ready &&
                    probe.session != null) probe.session.resumeSignal();
        }
        joinWaitingSessions();
    }

    public void setForeground(boolean value) {
        boolean changed = foreground != value;
        foreground = value;
        if (changed) {
            if (started) android.util.Log.i("FarlinkSignal",
                    value ? "foreground signal=" + signalStatus + " waiting=" + recovery.waiting() : "background");
            scheduleRecovery();
        }
        if (viewer != null) viewer.syncGamepads();
        if (receiver != null) receiver.foreground(value);
        if (viewer == null) return;
        if (!value) viewer.releaseInput();
        viewer.updateClipboardMonitor();
        if (viewer.session != null) {
            viewer.session.control(2, value && viewer.audioEnabled ? 1 : 0);
            if (value) viewer.attachSurface();
            else viewer.session.surface(null);
            viewer.armHdrTimeout();
        }
    }

    public void stop() {
        main.removeCallbacks(recoverOnMain);
        if (networks != null) {
            var current = networks;
            networks = null;
            try {
                context.getSystemService(ConnectivityManager.class).unregisterNetworkCallback(current);
            } catch (RuntimeException ignored) { }
        }
        recovery.reset();
        if (viewer != null) viewer.finish("closed", "cancelled", false);
        if (probe != null) probe.close();
        stopSignaling();
        started = false;
        lastAttempt = 0;
        lastProbeAttempt = 0;
    }

    private void emit(String method, Map<String, Object> args) {
        if (channel != null) channel.invokeMethod(method, args);
    }

    private void publishSignal(String status, String id) {
        if (!signalStatus.equals(status)) android.util.Log.i("FarlinkSignal", "identity=" + status);
        signalStatus = status;
        deviceId = id.split("@", 2)[0];
        receiver.signalState(signaling, deviceId, status.equals("connected"));
        emit("mobileSignal", mapOf("status", status, "deviceId", deviceId, "trustedCertFingerprint", trustedCertFingerprint));
    }

    private void stopSignaling() {
        receiver.stop("");
        signalRejected = false;
        ++signalGeneration;
        if (signaling != null) signaling.close();
        signaling = null;
        publishSignal("closed", "");
    }

    private boolean interactive() {
        if (!started || !foreground || !focused || activity == null || activity.isFinishing() ||
                activity.isDestroyed() || !activity.hasWindowFocus() || receiver.active()) return false;
        PowerManager power = context.getSystemService(PowerManager.class);
        KeyguardManager lock = context.getSystemService(KeyguardManager.class);
        if (power == null || !power.isInteractive() || lock == null || lock.isKeyguardLocked()) return false;
        MediaRouter router = context.getSystemService(MediaRouter.class);
        MediaRouter.RouteInfo route = router == null ? null : router.getSelectedRoute(MediaRouter.ROUTE_TYPE_LIVE_VIDEO);
        return route == null || route == router.getDefaultRoute() ||
                route.getPlaybackType() != MediaRouter.RouteInfo.PLAYBACK_TYPE_REMOTE;
    }

    private boolean canStartDisplay() {
        return viewer == null && probe == null && signaling != null && signaling.identityOnline(deviceId) &&
                signalStatus.equals("connected") && interactive();
    }

    static Map<String, Object> displayInvitePayload(JSONObject invite, String localId) {
        if (localId.isEmpty() || !localId.equals(invite.opt("to"))) return null;
        return mapOf("from", invite.optString("from"), "to", localId,
                "from_key", invite.optString("from_key"), "to_key", invite.optString("to_key"),
                "nonce", invite.optString("nonce"), "time", invite.optLong("time"));
    }

    private void ensureSignaling() {
        if (host.isEmpty()) {
            publishSignal("closed", "");
            return;
        }
        if (signaling != null && !signaling.isClosed()) {
            publishSignal(signalStatus, deviceId);
            return;
        }
        long generation = ++signalGeneration;
        signalRejected = false;
        publishSignal("connecting", "");
        signaling = new NativeSession(context, host, port, "", "", caCertPath, new Listener() {
            @Override public void signaling(int state, String id) {
                if (generation != signalGeneration || !started) return;
                String status = switch (state) {
                    case 0 -> "connecting";
                    case 1 -> "connected";
                    case 4 -> "reconnecting";
                    case 6 -> "tls_cert_error";
                    case 2 -> "failed";
                    default -> "closed";
                };
                signalRejected = state == 2 || state == 5 || state == 6;
                publishSignal(status, id);
                if (state == 1) joinWaitingSessions();
            }
            @Override public void controlActivity(JSONObject activity) {
                if (generation != signalGeneration || !started) return;
                if ("account_control_policy_changed".equals(activity.opt("type")))
                    emit("mobileControlPolicyChanged", mapOf());
                else if (deviceId.equals(activity.opt("to")))
                    emit("mobileControlActivity", mapOf("report", activity.toString()));
            }
            @Override public void displayInvite(JSONObject invite) {
                if (generation != signalGeneration || !canStartDisplay()) return;
                Map<String, Object> payload = displayInvitePayload(invite, deviceId);
                if (payload != null) emit("mobileDisplayInvite", payload);
            }
            @Override public void signalingEnded(String reason) {
                if (generation != signalGeneration || !started) return;
                boolean tlsError = signalStatus.equals("tls_cert_error");
                publishSignal(tlsError ? "tls_cert_error" : "failed", deviceId);
                if (viewer != null && !viewer.direct && !viewer.ready)
                    viewer.finish("failed", tlsError ? "tls_cert_error" : "signaling_failed", false, reason);
                if (probe != null && !probe.direct && !probe.ready)
                    probe.fail(reason);
            }
        });
        signaling.start();
    }

    static final class ViewerAccess {
        final boolean accountTrustOnly, remember;
        final String password, mode;

        ViewerAccess(Map<?, ?> args, boolean direct) {
            accountTrustOnly = args.containsKey("accountTrustOnly") && bool(args, "accountTrustOnly");
            mode = direct ? "direct" : string(args, "connectionMode");
            if (accountTrustOnly && !mode.equals("auto") && !mode.equals("p2p") && !mode.equals("relay"))
                throw new IllegalArgumentException("Device trust requires a signaling connection");
            password = accountTrustOnly ? "" : string(args, "password");
            remember = !accountTrustOnly && bool(args, "rememberPassword");
            if (password.length() > 128 || password.contains("@") || password.indexOf('\0') >= 0)
                throw new IllegalArgumentException("Invalid access password");
        }
    }

    private void connect(Map<?, ?> args, MethodChannel.Result result) {
        if (receiver.active()) {
            result.error("hosting", "请先停止本机被控", null);
            return;
        }
        long attempt = whole(args, "attempt", 1, Long.MAX_VALUE);
        if (attempt <= lastAttempt) {
            result.error("stale_attempt", "This connection attempt was cancelled or superseded", null);
            return;
        }
        String address = string(args, "host").trim();
        String remote = string(args, "remoteId").replace(" ", "");
        boolean direct = !address.isEmpty();
        if (direct == !remote.isEmpty()) throw new IllegalArgumentException("Supply either a LAN address or a device ID");
        ViewerAccess access = new ViewerAccess(args, direct);
        if (access.accountTrustOnly && (remote.equals(deviceId) || !canStartDisplay())) {
            result.error("display_unavailable", "A foreground, idle device ID connection is required", null);
            return;
        }
        if (direct) {
            int directPort = integer(args, "port", 1, 65535);
            if (address.startsWith("[") && address.endsWith("]")) address = address.substring(1, address.length() - 1);
            remote = NativeSession.directEndpoint((address.contains(":") ? "[" + address + "]" : address) + ":" + directPort);
            if (remote.isEmpty()) throw new IllegalArgumentException("Invalid LAN endpoint");
        } else {
            if (host.isEmpty()) {
                result.error("signal_not_configured", "Configure a signaling server before connecting by device ID", null);
                return;
            }
            if (remote.length() > 128 || remote.contains(":") || remote.contains("@") ||
                    remote.chars().anyMatch(ch -> ch <= 32 || ch == 127))
                throw new IllegalArgumentException("Invalid device ID");
        }
        boolean viewOnly = bool(args, "viewOnly");
        int preset = integer(args, "preset", 0, 4);
        int fps = integer(args, "fps", 15, 240);
        int ipFamily = args.containsKey("ipFamily") ? integer(args, "ipFamily", 0, 6) : 0;
        if (ipFamily != 0 && ipFamily != 4 && ipFamily != 6)
            throw new IllegalArgumentException("Invalid IP family");
        if (viewer != null) viewer.finish("closed", "superseded", false);
        if (probe != null && probe.remote.equals(remote)) probe.close();
        lastAttempt = attempt;
        String savedDeviceId = direct && args.get("savedDeviceId") instanceof String id ? id.trim() : "";
        viewer = new Viewer(attempt, direct, remote, savedDeviceId, access, viewOnly, result);
        viewer.ipFamily = ipFamily;
        viewer.videoSettings.requestedPreset = preset;
        viewer.videoSettings.requestedFps = fps;
        viewer.begin();
    }

    private void probeConnect(Map<?, ?> args, MethodChannel.Result result) {
        if (receiver.active() || (viewer != null && viewer.accountTrustOnly) ||
                (args.containsKey("accountTrustOnly") && bool(args, "accountTrustOnly"))) {
            result.success(false);
            return;
        }
        long attempt = whole(args, "attempt", 1, Long.MAX_VALUE);
        if (attempt <= lastProbeAttempt) {
            result.success(false);
            return;
        }
        String address = string(args, "host").trim();
        String remote = string(args, "remoteId").replace(" ", "");
        boolean direct = !address.isEmpty();
        if (direct == !remote.isEmpty()) throw new IllegalArgumentException("Supply either a LAN address or a device ID");
        if (direct) {
            int directPort = integer(args, "port", 1, 65535);
            if (address.startsWith("[") && address.endsWith("]")) address = address.substring(1, address.length() - 1);
            remote = NativeSession.directEndpoint((address.contains(":") ? "[" + address + "]" : address) + ":" + directPort);
            if (remote.isEmpty()) throw new IllegalArgumentException("Invalid LAN endpoint");
        } else {
            if (host.isEmpty() || remote.length() > 128 || remote.contains(":") || remote.contains("@") ||
                    remote.chars().anyMatch(ch -> ch <= 32 || ch == 127)) {
                result.success(false);
                return;
            }
        }
        String password = string(args, "password");
        boolean remember = bool(args, "rememberPassword");
        if (probe != null) probe.close();
        lastProbeAttempt = attempt;
        probe = new Probe(attempt, direct, remote, password, remember, result);
        probe.connectionMode = direct ? "direct" : string(args, "connectionMode");
        probe.begin();
    }

    private boolean fileCommand(NativeSession session, String action, Map<?, ?> args) {
        return files.command(session, whole(args, "binding", 1, Long.MAX_VALUE), action, args);
    }

    private final class Probe extends Listener {
        final long attempt;
        final boolean direct, remember;
        final String remote, credentialScope;
        String password;
        NativeSession session;
        MethodChannel.Result connectResult;
        boolean joining, ready, hostInfoReceived;
        String connectionMode;
        long nextControlRequestId = 1;

        Probe(long attempt, boolean direct, String remote, String password,
              boolean remember, MethodChannel.Result result) {
            this.attempt = attempt;
            this.direct = direct;
            this.remote = remote;
            this.password = password;
            this.remember = remember;
            this.connectResult = result;
            this.credentialScope = "remote-password:" + host.toLowerCase(java.util.Locale.ROOT) + ":" + port + ":" + remote;
        }

        boolean current() { return probe == this; }

        void begin() {
            credentials.execute(() -> {
                String resolved;
                try { resolved = password.isEmpty() ? secrets.get(credentialScope) : password; }
                catch (Exception error) {
                    main.post(() -> { if (current()) fail("credential_store"); });
                    return;
                }
                main.post(() -> {
                    if (!current()) return;
                    password = resolved;
                    try {
                        session = new NativeSession(context, host, port, remote, resolved, caCertPath, this);
                        session.setDataOnly();
                        session.setConnectionMode(connectionMode);
                        if (direct) session.setLocalDeviceId(deviceId);
                        session.start();
                        if (!direct) recoverSignal(true);
                    } catch (RuntimeException | LinkageError error) {
                        fail("native_unavailable");
                    }
                });
            });
        }

        void join() {
            if (joining || deviceId.isEmpty() || session == null) return;
            joining = true;
            session.connectAs(deviceId);
        }

        @Override public void connected() {
            if (!current() || ready) return;
            // Mute audio and pause video stream so headless discovery uses zero media bandwidth.
            session.control(2, 0);
            try {
                JSONObject previewOff = new JSONObject();
                previewOff.put("type", "deskhub_preview");
                previewOff.put("version", 2);
                previewOff.put("request_id", 1);
                previewOff.put("width", 640);
                previewOff.put("height", 360);
                previewOff.put("fps", 0);
                previewOff.put("quality", 0);
                previewOff.put("frame_rate", 30);
                previewOff.put("preference", 1);
                previewOff.put("adaptive_resolution", false);
                previewOff.put("audio", false);
                session.sendControlJson(previewOff.toString());
            } catch (Exception ignored) { }
            credentials.execute(() -> {
                try {
                    if (remember && !password.isEmpty()) secrets.put(credentialScope, password);
                } catch (Exception ignored) {
                } finally { password = ""; }
                main.post(() -> {
                    if (!current()) return;
                    ready = true;
                    completeProbe();
                });
            });
        }

        void completeProbe() {
            if (ready && hostInfoReceived && connectResult != null) {
                connectResult.success(true);
                connectResult = null;
            }
        }

        @Override public void fileTransfer(String name, double progress, boolean sending, File received) {
            if (current()) files.progress(session, name, progress, sending, received);
        }

        @Override public void data(JSONObject message) {
            if (!current()) return;
            files.data(session, message);
            if (message.optJSONObject("host_info") != null) {
                hostInfoReceived = true;
                completeProbe();
            }
            if ("automation_result".equals(message.optString("type"))) {
                emit("mobileEvent", mapOf("automation_result", message.toString()));
            }
        }

        @Override public void ended(String reason) {
            if (current()) fail(reason);
        }

        @Override public void passwordRejected(String reason) {
            if (current()) fail(reason);
        }

        void command(String action, Map<?, ?> args, MethodChannel.Result result) {
            if (!ready || session == null || session.isClosed()) { result.success(false); return; }
            if (action.startsWith("files")) { result.success(fileCommand(session, action, args)); return; }
            switch (action) {
                case "listInstalledApps": {
                    long reqId = args.get("request_id") instanceof Number ? integer(args, "request_id", 1, Integer.MAX_VALUE) : ++nextControlRequestId;
                    int offset = integer(args, "offset", 0, 100000);
                    int limit = integer(args, "limit", 1, 500);
                    boolean includeIcons = bool(args, "include_icons");
                    int iconSize = integer(args, "icon_size", 16, 128);
                    try {
                        JSONObject arguments = new JSONObject();
                        arguments.put("operation", "list_installed_apps");
                        arguments.put("offset", offset);
                        arguments.put("limit", limit);
                        arguments.put("include_icons", includeIcons);
                        if (includeIcons) arguments.put("icon_size", iconSize);
                        JSONObject msg = new JSONObject();
                        msg.put("type", "automation");
                        msg.put("version", 1);
                        msg.put("id", reqId);
                        msg.put("method", "desktop");
                        msg.put("arguments", arguments);
                        result.success(session.sendControlJson(msg.toString()));
                    } catch (Exception e) {
                        result.success(false);
                    }
                    return;
                }
                case "launchApp": {
                    String app = string(args, "application").trim();
                    if (app.isEmpty()) { result.success(false); return; }
                    long reqId = args.get("request_id") instanceof Number ? integer(args, "request_id", 1, Integer.MAX_VALUE) : ++nextControlRequestId;
                    try {
                        JSONObject arguments = new JSONObject();
                        arguments.put("operation", "launch");
                        arguments.put("application", app);
                        JSONObject msg = new JSONObject();
                        msg.put("type", "automation");
                        msg.put("version", 1);
                        msg.put("id", reqId);
                        msg.put("method", "desktop");
                        msg.put("arguments", arguments);
                        result.success(session.sendControlJson(msg.toString()));
                    } catch (Exception e) {
                        result.success(false);
                    }
                    return;
                }
                case "power": {
                    String op = string(args, "op");
                    if (op.isEmpty()) op = string(args, "action");
                    int flag = "lock".equals(op) ? 1 : "shutdown".equals(op) ? 2 : "reboot".equals(op) ? 3 : -1;
                    if (flag < 0) { result.success(false); return; }
                    try {
                        JSONObject sc = new JSONObject();
                        sc.put("flag", flag);
                        JSONObject msg = new JSONObject();
                        msg.put("type", 6);
                        msg.put("service_command", sc);
                        result.success(session.sendControlJson(msg.toString()));
                    } catch (Exception e) {
                        result.success(false);
                    }
                    return;
                }
                default:
                    result.success(false);
            }
        }

        void fail(String reason) {
            if (!current()) return;
            if (connectResult != null) {
                connectResult.success(false);
                connectResult = null;
            }
            close();
        }

        void close() {
            if (!current()) return;
            files.close(session);
            probe = null;
            password = "";
            if (connectResult != null) {
                connectResult.success(false);
                connectResult = null;
            }
            if (session != null) {
                session.close();
                session = null;
            }
        }
    }

    private final class Viewer extends Listener implements TextureRegistry.SurfaceProducer.Callback, AndroidHdrView.Sink {
        final long attempt;
        final boolean direct, viewOnlyLocked, remember, accountTrustOnly;
        final String remote, credentialScope;
        final Set<Integer> keys = new HashSet<>();
        final RemoteVideoSettings videoSettings = new RemoteVideoSettings(preferences);
        final String connectionMode;
        int ipFamily;
        boolean supportsSubscription;
        int maxCustomBitrateMbps;
        NativeSession session;
        TextureRegistry.SurfaceProducer producer;
        MethodChannel.Result connectionResult, qualityResult, privacyResult;
        Runnable qualityTimeout, privacyTimeout, initialSettingsTimeout;
        boolean initialSettingsPending, initialSettingsResolved;
        int initialSettingsRetries;
        String password;
        String connectionPhase, connectionDetail;
        boolean joining;
        final long beganAt = SystemClock.elapsedRealtime();
        String loggedPhase;
        boolean relayConnecting;
        final DisplaySlots displays = new DisplaySlots();
        // Preserve the original key across empty host-info snapshots. A
        // second missing snapshot must not replace the pin with an empty key.
        String missingDisplayKey = "";
        final Runnable displayRecoveryTimeout = () -> {
            if (current() && !missingDisplayKey.isEmpty())
                finish("closed", "display_removed", false);
        };

        void clearDisplayRecovery() {
            missingDisplayKey = "";
            main.removeCallbacks(displayRecoveryTimeout);
        }

        boolean supportsSuperScreen, supportsSessionVirtualDisplay, supportsPowerActions;
        boolean supportsNativeVirtualMode;
        boolean superScreenEnabled, superScreenActive, superScreenPending;
        String superScreenError = "";
        int superScreenWidth, superScreenHeight, superScreenFps;
        final VirtualDisplays virtual = new VirtualDisplays();
        int virtualDisplayLimit = 4;
        final List<List<Integer>> virtualModes = new ArrayList<>();
        final Runnable virtualDisplayTimeout = () -> {
            if (!current() || virtual.pending == 0) return;
            virtual.pending = 0;
            virtual.error = "virtual_unconfirmed";
            event(displayCapabilitiesState());
        };
        long nextControlRequestId = 1;
        int selectedDisplay;
        boolean awaitingDisplay;
        final Set<Integer> heldMouseButtons = new HashSet<>();
        float pointerX = .5f, pointerY = .5f;
        double wheelRemainderX, wheelRemainderY;
        boolean watchOnly, ready, desiredPrivacy, usedSavedPassword;
        boolean updateFrameArmed;
        final PhysicalGamepads pads = new PhysicalGamepads(main);
        long gamepadTicket;
        void syncGamepads() {
            boolean allow = current() && ready && foreground && focused && !watchOnly && !viewOnlyLocked && !accountTrustOnly && !finishing && missingDisplayKey.isEmpty();
            pads.bind(allow ? session : null, allow ? gamepadTicket : 0);
        }
        boolean audioEnabled = true;
        boolean shareClipboard = true;
        private final ClipboardManager clipboardManager = context.getSystemService(ClipboardManager.class);
        private final ClipboardManager.OnPrimaryClipChangedListener clipboardListener = this::sendLocalClipboard;
        private boolean monitoringClipboard;
        private long clipboardTimestamp;
        final Map<String, Object> record;
        byte[] wallpaper;
        int videoWidth, videoHeight;
        boolean copyPending, screenshotSaved, previewScheduled, finishing;
        long revision;
        final Runnable previewTick = () -> {
            previewScheduled = false;
            capturePreview();
        };

        Viewer(long attempt, boolean direct, String remote, String savedDeviceId, ViewerAccess access,
               boolean viewOnly, MethodChannel.Result result) {
            accountTrustOnly = access.accountTrustOnly;
            awaitingDisplay = accountTrustOnly;
            connectionMode = access.mode;
            password = access.password;
            remember = access.remember;
            this.attempt = attempt;
            this.direct = direct;
            this.remote = remote;
            connectionPhase = direct ? "lan_connecting" :
                    recovery.waiting() ? "waiting_network" : "signaling_identity";
            connectionDetail = direct ? "LAN · " + remote : "";
            String id = direct ? "lan:" + (savedDeviceId.isEmpty() ? remote : savedDeviceId) : remote;
            record = mapOf("id", id, "scope", direct ? "" : previewScope(), "display_name", remote,
                    "lan", direct, "has_saved_password", remember);
            if (direct) {
                int colon = remote.lastIndexOf(':');
                record.put("endpoint", remote);
                record.put("lan_address", remote.substring(0, colon).replace("[", "").replace("]", ""));
                record.put("lan_port", Integer.parseInt(remote.substring(colon + 1)));
                record.put("lan_device_id", savedDeviceId);
            }
            this.watchOnly = viewOnly;
            this.viewOnlyLocked = false;
            connectionResult = result;
            credentialScope = "remote-password:" + host.toLowerCase(java.util.Locale.ROOT) + ":" + port + ":" + remote;
        }

        boolean current() { return viewer == this; }

        private AndroidHdrView hdrView;
        private Surface hdrSurface;
        private HdrPlayback hdr = HdrPlayback.OFF;
        private String hdrUnavailable = "hdr_host_unavailable";
        private String hdrTimeoutReason = "hdr_stream_unavailable";
        private final Runnable hdrTimeout = this::onHdrTimeout;

        void onHdrTimeout() {
            if (!current() || !foreground || !hdr.requested() || hdr.active()) return;
            hdr = hdr.timeout(hdrSurface != null && supportsSubscription);
            if (hdr == HdrPlayback.RECOVERING) {
                // A route change can drop the host's acknowledged subscription.
                // Reassert it once, without replacing an in-flight quality edit.
                if (videoSettings.pending) sendVideoSettings(videoSettings.selection, videoSettings.requestId);
                else sendInitialVideoSettings(videoSettings.requestedTarget());
                armHdrTimeout();
            } else {
                changeHdr(false, hdrTimeoutReason);
            }
        }

        void armHdrTimeout() {
            main.removeCallbacks(hdrTimeout);
            if (current() && foreground && hdr.requested() && !hdr.active())
                main.postDelayed(hdrTimeout,
                        hdr == HdrPlayback.LOST && hdrSurface != null && supportsSubscription ? 750 : 8000);
        }

        void publishHdr(String error) {
            if (hdr.active()) main.removeCallbacks(hdrTimeout);
            event(mapOf("hdrRequested", hdr.requested(), "hdrActive", hdr.active(),
                    "hdrInput", hdr.active(), "hdrUnavailable", hdrUnavailable, "hdrError", error,
                    "video_chroma", "420", "video_decoded_bits", hdr.active() ? 10 : 8,
                    "video_texture", hdr.active() ? "hdr10" : "nv12"));
        }

        void changeHdr(boolean enabled, String error) {
            main.removeCallbacks(hdrTimeout);
            hdr = enabled ? HdrPlayback.STARTING : HdrPlayback.OFF;
            session.detachSurfaceSync();
            if (hdrView != null) hdrView.setHdr(false);
            hdrView = null;
            hdrSurface = null;
            if (enabled) {
                hdrTimeoutReason = "hdr_stream_unavailable";
                armHdrTimeout();
            } else {
                attachSurface();
            }
            publishHdr(error);
            if (qualityResult != null) completeQuality(false);
            sendInitialVideoSettings(videoSettings.requestedTarget());
        }

        @Override public void attachHdr(AndroidHdrView view, Surface surface) {
            if (!current() || !hdr.requested() || session == null) return;
            if (hdrView != null && hdrView != view) detachHdr(hdrView);
            hdrView = view;
            hdrSurface = surface;
            view.setHdr(true);
            attachSurface();
            armHdrTimeout();
        }

        @Override public void detachHdr(AndroidHdrView view) {
            if (hdrView != view) return;
            view.setHdr(false);
            hdrView = null;
            hdrSurface = null;
            hdr = hdr.frame(false);
            main.removeCallbacks(hdrTimeout);
            if (current() && session != null) {
                session.detachSurfaceSync();
                armHdrTimeout();
                publishHdr("");
            }
        }


        Map<String, Object> videoSettingsState() {
            return mapOf("targetFps", videoSettings.requestedFps,
                    "qualityPreset", initialSettingsResolved ? videoSettings.reportedPreset() : videoSettings.requestedPreset,
                    "supportsHighFps", videoSettings.supportsHighFps,
                    "maxFps", videoSettings.maxFps(),
                    "supportsVideoSettings", videoSettings.supported,
                    "maxCustomBitrateMbps", maxCustomBitrateMbps,
                    "supportsResolutionCap", supportsSubscription,
                    "videoSettingsPending", videoSettings.pending,
                    "videoSettingsFailed", videoSettings.failed);
        }

        void publishVideoSettingsState() { event(videoSettingsState()); }

        void sendVideoSettings(RemoteVideoSettings.Values target, long request) {
            if (!supportsSubscription) {
                session.videoSettings(target, request);
                return;
            }
            JSONObject display = displays.bounds.optJSONObject(selectedDisplay);
            int width = display == null ? 0 : display.optInt("right") - display.optInt("left");
            int height = display == null ? 0 : display.optInt("bottom") - display.optInt("top");
            try {
                JSONObject demand = videoSettings.subscriptionForSelection(
                        target.frameRate, request, width, height, foreground && audioEnabled, watchOnly);
                if (hdr.requested()) demand.put("hdr", true).put("hdr_main10", true);
                session.sendControlJson(demand.toString());
            } catch (org.json.JSONException e) {
                throw new IllegalArgumentException("Invalid video subscription", e);
            }
        }

        void cancelInitialSettingsTimeout() {
            if (initialSettingsTimeout != null) main.removeCallbacks(initialSettingsTimeout);
            initialSettingsTimeout = null;
        }

        void sendInitialVideoSettings(RemoteVideoSettings.Values target) {
            if (!current() || session == null || !videoSettings.supported) {
                initialSettingsPending = false;
                initialSettingsResolved = true;
                return;
            }
            long request = videoSettings.begin(target);
            if (request < 0) {
                initialSettingsPending = false;
                initialSettingsResolved = true;
                return;
            }
            initialSettingsPending = true;
            cancelInitialSettingsTimeout();
            sendVideoSettings(target, request);
            publishVideoSettingsState();
            initialSettingsTimeout = () -> {
                videoSettings.expire(request);
                if (videoSettings.requestId == request) {
                    initialSettingsPending = false;
                    initialSettingsResolved = true;
                    publishVideoSettingsState();
                }
            };
            main.postDelayed(initialSettingsTimeout, 5000);
        }

        void reconcileInitialVideoSettings() {
            if (!ready || !videoSettings.supported || initialSettingsResolved || initialSettingsPending) return;
            RemoteVideoSettings.Values target = videoSettings.requestedTarget();
            if (!supportsSubscription && videoSettings.observed && videoSettings.applied.frameRate == target.frameRate &&
                    videoSettings.applied.quality == target.quality &&
                    videoSettings.applied.preference == target.preference) {
                initialSettingsResolved = true;
                return;
            }
            initialSettingsRetries = 0;
            sendInitialVideoSettings(target);
        }

        void observeHostVideoSettings(JSONObject info) {
            JSONObject settings = info.optJSONObject("video_settings");
            int quality = settings == null ? info.optInt("quality", -1) : settings.optInt("quality", -1);
            int fps = settings == null ? info.optInt("frame_rate", info.optInt("fps", -1))
                    : settings.optInt("frame_rate", settings.optInt("fps", -1));
            int preference = settings == null ? info.optInt("preference", videoSettings.applied.preference)
                    : settings.optInt("preference", videoSettings.applied.preference);
            if (quality >= 0 && fps > 0)
                videoSettings.observe(new RemoteVideoSettings.Values(quality, fps, preference));
        }

        void rememberDevice() {
            for (int i = 0; i < recentDevices.size(); ++i) {
                Map<String, Object> previous = recentDevices.get(i);
                if (!record.get("id").equals(previous.get("id")) || !record.get("scope").equals(previous.get("scope"))) continue;
                for (String key : new String[]{"file", "wallpaper_file", "screenshot_file",
                        "host_name", "platform", "wake_mac"})
                    if (previous.containsKey(key)) record.putIfAbsent(key, previous.get(key));
                if (record.containsKey("host_name")) record.put("display_name", record.get("host_name"));
                recentDevices.remove(i);
                break;
            }
            recentDevices.add(0, record);
            persistDevices();
            publishPreviews();
            refreshPreview();
        }

        @Override public void wallpaperPreview(byte[] jpeg) {
            if (accountTrustOnly || !current() || !savePreviews || jpeg == null || jpeg.length == 0) return;
            wallpaper = jpeg;
            if (ready && previewSource.equals("wallpaper")) refreshPreview();
        }

        void refreshPreview() {
            if (accountTrustOnly) return;
            main.removeCallbacks(previewTick);
            ++revision;
            copyPending = screenshotSaved = previewScheduled = false;
            if (!savePreviews) { wallpaper = null; return; }
            if (!ready) return;
            if (previewSource.equals("screenshot")) schedulePreview();
            else if (wallpaper != null) savePreview(wallpaper, null);
        }

        void schedulePreview() {
            if (accountTrustOnly || !ready || !savePreviews || !previewSource.equals("screenshot") ||
                    videoWidth <= 0 || videoHeight <= 0) return;
            main.removeCallbacks(previewTick);
            previewScheduled = main.postDelayed(previewTick, 300);
        }

        // PixelCopy reads the decoder surface, including external textures
        // that do not appear in Flutter's repaint boundary. One image per
        // update notice, returned only to the active overlay, never on disk.
        boolean takeUpdateFrame(MethodChannel.Result result) {
            if (!updateFrameArmed || !current() || !ready || session == null || accountTrustOnly)
                return false;
            updateFrameArmed = false;
            return session.copyVideoPreview(videoWidth, videoHeight, bitmap -> {
                if (bitmap == null || credentials.isShutdown()) {
                    if (bitmap != null) bitmap.recycle();
                    result.success(null);
                    return;
                }
                credentials.execute(() -> {
                    byte[] jpeg = null;
                    try {
                        java.io.ByteArrayOutputStream output = new java.io.ByteArrayOutputStream();
                        if (bitmap.compress(Bitmap.CompressFormat.JPEG, 90, output))
                            jpeg = output.toByteArray();
                    } catch (RuntimeException ignored) {
                        // The stream can be retiring during an OS update.
                    } finally {
                        bitmap.recycle();
                    }
                    byte[] picture = jpeg;
                    main.post(() -> result.success(picture));
                });
            });
        }

        void capturePreview() {
            if (accountTrustOnly || !current() || !ready || !savePreviews || !previewSource.equals("screenshot") ||
                    copyPending || session == null || (!finishing && screenshotSaved)) return;
            long request = revision;
            long generation = previewGeneration;
            copyPending = session.copyVideoPreview(videoWidth, videoHeight, bitmap -> {
                if (request != revision || generation != previewGeneration || !savePreviews ||
                        !previewSource.equals("screenshot") || credentials.isShutdown()) {
                    if (bitmap != null) bitmap.recycle();
                    return;
                }
                copyPending = false;
                if (bitmap != null) savePreview(null, bitmap);
            });
        }

        void savePreview(byte[] jpeg, Bitmap screenshot) {
            final long generation = previewGeneration;
            final long request = ++revision;
            // Each version has a new path so Flutter's FileImage cache cannot
            // serve the previous connection after mobilePreviewState arrives.
            File target = new File(previewDirectory, UUID.randomUUID() + ".jpg");
            credentials.execute(() -> {
                AtomicFile file = new AtomicFile(target);
                FileOutputStream stream = null;
                try {
                    stream = file.startWrite();
                    if (jpeg != null) stream.write(jpeg);
                    else if (!screenshot.compress(Bitmap.CompressFormat.JPEG, 78, stream))
                        throw new IOException("Could not encode preview");
                    file.finishWrite(stream);
                } catch (IOException error) {
                    file.failWrite(stream);
                    return;
                } finally {
                    if (screenshot != null) screenshot.recycle();
                }
                main.post(() -> {
                    if (!savePreviews || generation != previewGeneration || request != revision ||
                            recentDevices.stream().noneMatch(entry -> entry == record)) {
                        file.delete();
                        return;
                    }
                    File old = previewFile(record.put(jpeg != null ? "wallpaper_file" : "screenshot_file",
                            target.getName()));
                    File legacy = previewFile(record.remove("file"));
                    screenshotSaved = jpeg == null;
                    persistDevices();
                    if (old != null) old.delete();
                    if (legacy != null) legacy.delete();
                    publishPreviews();
                });
            });
        }

        void event(Map<String, Object> args) {
            java.util.HashMap<String, Object> value = new java.util.HashMap<>(args);
            value.put("attempt", attempt);
            // These are deltas. Keep the frequent privacy-only events unchanged.
            if (value.containsKey("status") || value.containsKey("width") ||
                    value.containsKey("traversal") || value.containsKey("connection_phase")) {
                Object status = value.get("status");
                if ("failed".equals(status) || "disconnected".equals(status) || "closed".equals(status))
                    connectionPhase = (String)status;
                else if (ready) connectionPhase = videoWidth > 0 && videoHeight > 0 ? "connected" : "waiting_frame";
                else if (value.get("connection_phase") instanceof String phase) connectionPhase = phase;
                if (!connectionPhase.equals(loggedPhase)) {
                    loggedPhase = connectionPhase;
                    android.util.Log.i("FarlinkSignal", "attempt=" + attempt + " phase=" + loggedPhase +
                            " elapsed_ms=" + (SystemClock.elapsedRealtime() - beganAt));
                }
                value.put("connection_phase", connectionPhase);
                if (!connectionDetail.isEmpty()) value.put("connection_detail", connectionDetail);
            }
            emit("mobileSession", value);
        }

        void begin() {
            event(mapOf("status", "connecting", "qualityPreset", videoSettings.requestedPreset,
                    "targetFps", videoSettings.requestedFps));
            if (accountTrustOnly) {
                startSession("", false);
                return;
            }
            credentials.execute(() -> {
                final boolean fromStore = password.isEmpty();
                String resolved;
                try { resolved = fromStore ? secrets.get(credentialScope) : password; }
                catch (Exception error) {
                    main.post(() -> { if (current()) finish("failed", "credential_store", false); });
                    return;
                }
                final boolean savedUsed = fromStore && !resolved.isEmpty();
                main.post(() -> startSession(resolved, savedUsed));
            });
        }

        private void startSession(String resolved, boolean savedUsed) {
            if (!current()) return;
            usedSavedPassword = savedUsed;
            password = resolved;
            try {
                producer = textures.createSurfaceProducer(TextureRegistry.SurfaceLifecycle.resetInBackground);
                session = new NativeSession(context, host, port, remote, resolved, caCertPath, accountTrustOnly, this);
                session.setConnectionMode(connectionMode);
                session.setIpFamily(ipFamily);
                session.setWatchOnly(watchOnly);
                if (direct) session.setLocalDeviceId(deviceId);
                session.detachSurfaceSync();
                producer.setSize(1280, 720);
                producer.setCallback(this);
                session.start();
                attachSurface();
                if (accountTrustOnly) {
                    // Use the current identity without reconnecting it or republishing its state.
                    join();
                } else if (!direct) {
                    recoverSignal(true);
                }
            } catch (RuntimeException | LinkageError error) {
                finish("failed", "native_unavailable", false);
            }
        }

        void waitForIdentity() {
            if (!current() || direct || ready || joining) return;
            String phase = recovery.waiting() ? "waiting_network" : "signaling_identity";
            if (!connectionPhase.equals(phase)) event(mapOf("connection_phase", phase));
        }

        void join() {
            if (joining || deviceId.isEmpty() || session == null) return;
            joining = true;
            event(mapOf("connection_phase", "signaling"));
            session.connectAs(deviceId);
        }

        void attachSurface() {
            if (!current() || !foreground || producer == null || session == null) return;
            if (!hdr.requested()) session.surface(producer.getSurface());
            else if (hdrSurface != null && hdrSurface.isValid()) session.surface(hdrSurface);
        }
        @Override public void onSurfaceAvailable() { syncGamepads(); if (!hdr.requested()) attachSurface(); }
        @Override public void onSurfaceCleanup() {
            if (hdr.requested()) return;
            releaseInput();
            if (session != null) session.detachSurfaceSync();
        }
        @Override public void status(String message) {
            if (current() && !ready) event(mapOf("status", "connecting",
                    "connection_phase", direct ? "lan_connecting" : "signaling"));
        }
        @Override public void authenticating() {
            if (current() && !ready && !direct && connectionPhase.equals("signaling"))
                event(mapOf("connection_phase", "authenticating"));
        }
        @Override public void signaling(int state, String id) {
            if (current() && !ready && !direct && state == 1 &&
                    (connectionPhase.equals("authenticating") || connectionPhase.equals("signaling")))
                event(mapOf("connection_phase", "requesting"));
        }
        @Override public void connectionState(int state) {
            if (!current() || ready) return;
            String phase = state == 2 ? "gathering" : relayConnecting ? "turn_connecting" : "ice_checking";
            event(mapOf("status", "connecting", "connection_phase", phase));
        }
        @Override public void connected() {
            if (!current() || ready) return;
            session.control(2, foreground && audioEnabled ? 1 : 0);
            if (accountTrustOnly) {
                publishConnected();
                return;
            }
            credentials.execute(() -> {
                try {
                    if (remember) {
                        if (!password.isEmpty()) secrets.put(credentialScope, password);
                    } else if (!usedSavedPassword) {
                        secrets.remove(credentialScope);
                    }
                } catch (Exception error) {
                    main.post(() -> { if (current()) finish("failed", "credential_store", false); });
                    return;
                } finally { password = ""; }
                main.post(this::publishConnected);
            });
        }

        // An adaptive panel can report 30 Hz while the invitation is idle.
        // Use its modes at this pixel size, never an unrelated display or
        // a higher refresh mode available only after downscaling.
        private int panelRefreshHz() {
            if (activity == null) return 0;
            android.view.Display panel = activity.getWindow().getDecorView().getDisplay();
            if (panel == null || !panel.isValid()) return 0;
            android.view.Display.Mode current = panel.getMode();
            int highest = Math.round(current.getRefreshRate());
            for (android.view.Display.Mode mode : panel.getSupportedModes()) {
                if (mode.getPhysicalWidth() == current.getPhysicalWidth() &&
                        mode.getPhysicalHeight() == current.getPhysicalHeight()) {
                    highest = Math.max(highest, Math.round(mode.getRefreshRate()));
                }
            }
            return highest;
        }

        private void publishConnected() {
            if (!current()) return;
            ready = true;
            syncGamepads();
            updateClipboardMonitor();
            if (!accountTrustOnly) rememberDevice();
            Map<String, Object> connectedEvent = mapOf("status", "connected");
            if (accountTrustOnly) connectedEvent.put("panel_refresh_hz", panelRefreshHz());
            connectedEvent.putAll(videoSettingsState());
            event(connectedEvent);
            reconcileInitialVideoSettings();
            if (connectionResult != null) {
                connectionResult.success(producer.id());
                connectionResult = null;
            }
        }
        @Override public void ended(String reason) {
            if (current()) finish(ready ? "disconnected" : "failed", "connection_failed", false, reason);
        }
        @Override public void hostDisconnected() {
            if (current()) finish("closed", "host_disconnect", false);
        }
        @Override public void passwordRejected(String reason) {
            if (!current()) return;
            if (accountTrustOnly) {
                finish("failed", "trust_rejected", false);
                return;
            }
            credentials.execute(() -> secrets.remove(credentialScope));
            finish("failed", "credential_rejected", true, reason);
        }
        @Override public void cursor(byte[] packet) {
            if (!current() || !ready || !foreground || awaitingDisplay || !missingDisplayKey.isEmpty() || !displays.has(selectedDisplay)) return;
            JSONObject source = displays.resolutions[selectedDisplay];
            if (source == null || (!source.optBoolean("is_virtual", false) &&
                    !virtual.owned.contains(source.optString("display_key", "")))) return;
            emit("mobileCursor", mapOf("attempt", attempt, "packet", packet, "slot", selectedDisplay));
        }
        @Override public void videoSize(int width, int height, boolean pq, int display) {
            // A JNI event already queued on the UI thread may be from the
            // physical monitor we just replaced. Never acknowledge it as the
            // first picture of an invited wireless display.
            if (!awaitingDisplay && missingDisplayKey.isEmpty() && (display == selectedDisplay || (display < 0 && !accountTrustOnly)))
                videoSize(width, height, pq);
        }
        @Override public void videoSize(int width, int height, boolean pq) {
            if (!current() || producer == null || width <= 0 || height <= 0) return;
            if (hdrSurface != null && hdr.active() != pq) {
                hdr = hdr.frame(pq);
                armHdrTimeout();
                publishHdr("");
            }
            if (!hdr.requested() && (producer.getWidth() != width || producer.getHeight() != height)) {
                if (session != null) session.detachSurfaceSync();
                producer.setSize(width, height);
                attachSurface();
            }
            videoWidth = width;
            videoHeight = height;
            schedulePreview();
            event(mapOf("width", width, "height", height, "frame_display", selectedDisplay));
        }
        @Override public void statistics(RemoteNetworkStatistics.Snapshot value) {
            if (!current()) return;
            if (value.report != null) {
                String route = switch (value.report.mode) {
                    case 0 -> "P2P direct";
                    case 1 -> "TURN relay";
                    case 3 -> "LAN";
                    default -> "";
                };
                if (!route.isEmpty()) connectionDetail = value.report.remoteEndpoint.isEmpty() ? route :
                        route + " · " + value.report.remoteEndpoint;
                relayConnecting = !ready && value.report.mode == 1;
                if (relayConnecting) event(mapOf("connection_phase", "turn_connecting"));
            }
            if (!ready) return;
            if (value.width > 0 && value.height > 0 && !screenshotSaved && !copyPending &&
                    !previewScheduled && savePreviews && previewSource.equals("screenshot")) capturePreview();
            Map<String, Object> stats = new java.util.HashMap<>();
            stats.put("fps", value.fps);
            stats.put("rtt_ms", Double.isFinite(value.rtt) ? value.rtt : null);
            if (Double.isFinite(value.latency) && value.latency >= 0)
                stats.put("frame_latency_ms", value.latency);
            String codec = codecLabel(value.localDecoder);
            if (codec.isEmpty()) codec = codecLabel(value.remoteEncoder);
            if (!codec.isEmpty()) stats.put("codec", codec);
            if (!value.remoteEncoder.isEmpty()) {
                stats.put("video_encoder", value.remoteEncoder);
                stats.put("hardware_encoder", hardwareCodec(value.remoteEncoder));
            }
            if (!value.localDecoder.isEmpty()) {
                stats.put("video_decoder", value.localDecoder);
                stats.put("hardware_decoder", hardwareCodec(value.localDecoder));
            }
            if (value.width > 0 && value.height > 0) {
                stats.put("video_chroma", "420");
                stats.put("video_decoded_bits", hdr.active() ? 10 : 8);
                stats.put("video_texture", hdr.active() ? "hdr10" : "nv12");
            }
            if (value.report != null) {
                stats.put("client_ip", endpointIp(value.report.localEndpoint));
                stats.put("remote_ip", endpointIp(value.report.remoteEndpoint));
                stats.put("audio_data_encrypted", value.report.audioDataSrtp);
                stats.put("traversal", value.report.mode == 3 ? "lan" : value.report.mode == 0 ? "direct" : value.report.mode == 1 ? "relay" : "unknown");
                stats.put("encrypted", value.report.srtp);
                RemoteNetworkStatistics.Traffic video = value.report.traffic[0];
                if (video != null) {
                    stats.put("video_bitrate_bps", video.inbound);
                    if (Double.isFinite(video.loss)) stats.put("video_loss", video.loss);
                }
            }
            event(stats);
        }
        @Override public void fileTransfer(String name, double progress, boolean sending, File received) {
            if (current()) files.progress(session, name, progress, sending, received);
        }

        @Override public void data(JSONObject message) {
            if (!current()) return;
            if ("host_restarting".equals(message.optString("type")) &&
                    "update".equals(message.optString("reason"))) {
                if (ready && !accountTrustOnly) {
                    updateFrameArmed = true;
                    event(mapOf("host_update", mapOf(
                            "retry_after_ms", message.optInt("retry_after_ms", 3000),
                            "window_ms", message.optInt("window_ms", 120000))));
                }
                return;
            }
            if ("host_disconnect".equals(message.optString("type"))) {
                event(mapOf("host_update_cancelled", true, "host_disconnected", true));
                return;
            }
            files.data(session, message);
            JSONObject info = message.optJSONObject("host_info");
            int msgType = message.optInt("type", -1);
            boolean resolutionUpdate = (msgType == 16 || msgType == 31 || msgType == 37)
                    && message.optJSONArray("display_resolutions") != null;
            if (info != null || resolutionUpdate) {
                // Slot zero is the initial placeholder until the invited viewer
                // selects its owned output. Bounds alone can outlive a hotplug.
                JSONObject previous = displays.has(selectedDisplay) ? displays.resolutions[selectedDisplay] : null;
                String key = missingDisplayKey.isEmpty()
                        ? previous == null ? "" : previous.optString("display_key", "")
                        : missingDisplayKey;
                boolean owned = !key.isEmpty() && virtual.owned.contains(key);
                boolean releasing = owned && virtual.pending != 0 && virtual.release.equals(key);
                displays.update(info != null ? info : message);
                if ((accountTrustOnly && !awaitingDisplay) || (owned && !releasing)) {
                    DisplaySlots.Pin status = displays.checkPin(selectedDisplay, key, owned);
                    if (status == DisplaySlots.Pin.REPLACED) {
                        finish("closed", "display_removed", false);
                        return;
                    }
                    if (status == DisplaySlots.Pin.MISSING) {
                        if (missingDisplayKey.isEmpty()) {
                            releaseInput();
                            missingDisplayKey = key;
                            main.postDelayed(displayRecoveryTimeout, 10000);
                        }
                        return;
                    }
                    if (!missingDisplayKey.isEmpty()) {
                        clearDisplayRecovery();
                        session.control(4, selectedDisplay);
                        syncGamepads();
                    }
                } else if (!accountTrustOnly && info != null && !displays.has(selectedDisplay)) {
                    selectedDisplay = 0;
                    session.control(4, 0);
                }
            }
            if (info != null) {
                String name = info.optString("host_name", "");
                if (!name.isEmpty()) {
                    record.put("host_name", name);
                    record.put("display_name", name);
                }
                record.put("platform", info.optString("platform", "unknown"));
                if (info.opt("mac_address") instanceof String mac && !mac.isEmpty()) record.put("wake_mac", mac);
                if (ready && !accountTrustOnly) { persistDevices(); publishPreviews(); }
                gamepadTicket = info.optLong("gamepad_ticket", 0);
                syncGamepads();
                supportsSuperScreen = info.optBoolean("supports_super_screen", false);
                supportsSessionVirtualDisplay = info.optBoolean("supports_session_virtual_display", false);
                supportsNativeVirtualMode = supportsSessionVirtualDisplay
                        && Boolean.TRUE.equals(info.opt("supports_native_virtual_mode"));
                int fallbackLimit = "macos".equals(info.optString("platform")) ? 1 : 4;
                int limit = info.optInt("virtual_display_limit", fallbackLimit);
                virtualDisplayLimit = limit > 0 && limit <= 4 ? limit : fallbackLimit;
                virtualModes.clear();
                JSONArray modes = info.optJSONArray("virtual_display_modes");
                if (supportsSessionVirtualDisplay && modes != null && modes.length() <= 32) {
                    for (int i = 0; i < modes.length(); ++i) {
                        JSONArray mode = modes.optJSONArray(i);
                        if (mode == null || mode.length() != 3 || !(mode.opt(0) instanceof Integer width)
                                || !(mode.opt(1) instanceof Integer height) || !(mode.opt(2) instanceof Integer hz)
                                || width < 1 || width > 32768 || height < 1 || height > 32768
                                || hz < 1 || hz > 1000) continue;
                        List<Integer> triple = java.util.Arrays.asList(width, height, hz);
                        if (!virtualModes.contains(triple)) virtualModes.add(triple);
                    }
                }
                supportsPowerActions = info.optBoolean("supports_power_actions", false);
                supportsSubscription = info.optBoolean("supports_deskhub_preview", false) &&
                        info.optBoolean("supports_deskhub_resolution", false);
                videoSettings.setSupported(info.optBoolean("supports_video_settings", false),
                        info.optBoolean("supports_high_fps", false));
                maxCustomBitrateMbps = !supportsSubscription || !videoSettings.supported ? 0
                        : info.optBoolean("supports_high_bitrate", false) ? 500 : 100;
                if (!videoSettings.pending) {
                    if (qualityResult != null) completeQuality(false);
                    if (initialSettingsPending) {
                        cancelInitialSettingsTimeout();
                        initialSettingsPending = false;
                    }
                }
                observeHostVideoSettings(info);
                Map<String, Object> hostEvent = mapOf("displayName", info.optString("host_name", ""),
                        "platform", info.optString("platform", ""),
                        "remote_version", info.optString("app_version", ""),
                        "capture_method", info.optString("capture_method", ""),
                        "supports_power_actions", supportsPowerActions);
                hdrUnavailable = supportsSubscription && videoSettings.supported &&
                        ("windows".equalsIgnoreCase(info.optString("platform")) ||
                         "macos".equalsIgnoreCase(info.optString("platform")))
                        ? AndroidHdrView.unavailable(activity) : "hdr_host_unavailable";
                hostEvent.put("selectedDisplay", selectedDisplay);
                hostEvent.put("hdrUnavailable", hdrUnavailable);
                hostEvent.putAll(videoSettingsState());
                hostEvent.putAll(displayCapabilitiesState());
                event(hostEvent);
                reconcileInitialVideoSettings();
            }
            if ("automation_result".equals(message.optString("type"))) {
                emit("mobileEvent", mapOf("automation_result", message.toString()));
                return;
            }
            if (resolutionUpdate && info == null) event(displayCapabilitiesState());
            if (msgType == 40) {
                JSONObject ss = message.optJSONObject("super_screen");
                if (ss != null) {
                    boolean accepted = ss.optBoolean("accepted", false);
                    boolean enabled = ss.optBoolean("enabled", false);
                    superScreenPending = false;
                    if (accepted) {
                        superScreenEnabled = enabled;
                        superScreenActive = enabled;
                        superScreenError = "";
                        superScreenWidth = ss.optInt("applied_width", ss.optInt("width", superScreenWidth));
                        superScreenHeight = ss.optInt("applied_height", ss.optInt("height", superScreenHeight));
                        superScreenFps = ss.optInt("applied_fps", ss.optInt("fps", superScreenFps));
                    } else {
                        superScreenError = ss.optString("error", "super_screen_rejected");
                    }
                    event(displayCapabilitiesState());
                }
            }
            if (msgType == 33) {
                JSONObject vd = message.optJSONObject("virtual_display");
                Map<String, Object> delta = new HashMap<>();
                if (vd != null && virtual.receive(vd, delta)) {
                    if (virtual.pending == 0) main.removeCallbacks(virtualDisplayTimeout);
                    delta.putAll(displayCapabilitiesState());
                    event(delta);
                }
            }
            if (supportsSubscription && "deskhub_preview_status".equals(message.optString("type"))) {
                long response = message.optLong("request_id", -1);
                if (!videoSettings.pending || response != videoSettings.requestId) return;
                if (hdr.requested() && !hdr.active()) {
                    if (hdr == HdrPlayback.STARTING &&
                            (!message.optBoolean("accepted") || !message.optBoolean("hdr_main10"))) {
                        changeHdr(false, message.has("hdr_main10") ? "hdr_requires_main10" : "hdr_host_unavailable");
                        return;
                    }
                    hdrTimeoutReason = message.optBoolean("hdr_source") ? "hdr_stream_unavailable" : "hdr_source_unavailable";
                    publishHdr("");
                }
                message = videoSettings.selection.status(response, message.optBoolean("accepted"));
                msgType = 12;
            }
            if (msgType == 12) {
                JSONObject settings = message.optJSONObject("video_settings");
                if (settings == null) return;
                long responseId = settings.optLong("request_id", -1);
                boolean initialResponse = initialSettingsPending && responseId == videoSettings.requestId;
                videoSettings.receive(message);
                if (initialResponse && !videoSettings.pending) {
                    cancelInitialSettingsTimeout();
                    initialSettingsPending = false;
                    RemoteVideoSettings.Values target = videoSettings.requestedTarget();
                    if (!videoSettings.failed && initialSettingsRetries == 0 &&
                            videoSettings.applied.frameRate != target.frameRate &&
                            videoSettings.supportsFrameRate(target.frameRate)) {
                        initialSettingsRetries++;
                        sendInitialVideoSettings(target);
                    } else {
                        initialSettingsResolved = true;
                    }
                }
                publishVideoSettingsState();
                if (qualityResult != null && !videoSettings.pending && responseId == videoSettings.requestId)
                    completeQuality(!videoSettings.failed);
            }
        }
        @Override public void privacyChanged() {
            if (!current() || session == null) return;
            RemotePrivacyScreen privacy = session.privacyScreen;
            long now = SystemClock.elapsedRealtime();
            event(mapOf("privacyAvailable", privacy.fresh(now) && privacy.desktopAvailable && privacy.supported,
                    "privacyActive", privacy.enabled(now)));
            if (privacyResult != null && !privacy.pending)
                completePrivacy(privacy.fresh(now) && privacy.enabled(now) == desiredPrivacy && privacy.failure.isEmpty());
        }

        private boolean canShareClipboard() {
            return current() && ready && !finishing && session != null && !session.isClosed()
                    && shareClipboard && !watchOnly && !viewOnlyLocked && clipboardManager != null;
        }

        private void updateClipboardMonitor() {
            boolean enabled = canShareClipboard();
            boolean active = enabled && foreground && focused;
            if (!enabled) clipboardTimestamp = 0;
            if (active == monitoringClipboard) return;
            monitoringClipboard = active;
            if (!active) {
                clipboardManager.removePrimaryClipChangedListener(clipboardListener);
                return;
            }
            clipboardManager.addPrimaryClipChangedListener(clipboardListener);
            // Android restricts clipboard access to the focused activity. Only
            // pick up text copied outside Farlink during this session.
            if (clipboardTimestamp == 0) clipboardTimestamp = System.currentTimeMillis();
            else sendLocalClipboard();
        }

        private void sendLocalClipboard() {
            if (!monitoringClipboard || !canShareClipboard()) return;
            try {
                ClipDescription description = clipboardManager.getPrimaryClipDescription();
                if (description == null || description.getTimestamp() <= clipboardTimestamp) return;
                ClipData clip = clipboardManager.getPrimaryClip();
                if (clip == null || clip.getItemCount() != 1) return;
                description = clip.getDescription();
                clipboardTimestamp = description.getTimestamp();
                if (description.getExtras() != null &&
                        description.getExtras().getBoolean(ClipDescription.EXTRA_IS_SENSITIVE, false)) return;
                CharSequence value = clip.getItemAt(0).getText();
                if (value == null || value.length() == 0 || value.length() > NativeSession.MAX_CLIPBOARD_BYTES) return;
                String text = value.toString();
                if (text.indexOf('\0') >= 0) return;
                byte[] bytes = text.getBytes(StandardCharsets.UTF_8);
                if (bytes.length <= NativeSession.MAX_CLIPBOARD_BYTES) session.sendClipboard(bytes);
            } catch (SecurityException ignored) {
                // Window focus can be withdrawn between the two clipboard calls.
            }
        }

        @Override public void clipboard(String text) {
            if (!monitoringClipboard || !canShareClipboard() || text.isEmpty() || text.indexOf('\0') >= 0) return;
            try {
                clipboardManager.setPrimaryClip(ClipData.newPlainText("Farlink", text));
                // The callback is asynchronous. Mark this write before it can
                // be observed as a new local copy and sent back to the peer.
                ClipDescription description = clipboardManager.getPrimaryClipDescription();
                if (description != null) clipboardTimestamp = description.getTimestamp();
            } catch (SecurityException ignored) {
                // A device policy may disallow updates to the system clipboard.
            }
        }

        void releaseInput() {
            pads.clear();
            if (session != null) {
                for (int code : keys) session.key(code, false);
                for (int down : heldMouseButtons)
                    session.pointer(pointerX, pointerY, down + 1, 0);
            }
            keys.clear();
            heldMouseButtons.clear();
            wheelRemainderX = wheelRemainderY = 0;
        }

        void command(String action, Map<?, ?> args, MethodChannel.Result result) {
            if (action.equals("releaseInput")) {
                releaseInput();
                syncGamepads();
                result.success(true);
                return;
            }
            if (action.equals("watchOnly")) {
                boolean enabled = bool(args, "enabled");
                if (!enabled && viewOnlyLocked) { result.success(false); return; }
                if (enabled) releaseInput();
                if (enabled) files.close(session);
                watchOnly = enabled;
                if (session != null) session.setWatchOnly(enabled);
                syncGamepads();
                updateClipboardMonitor();
                result.success(true);
                return;
            }
            if (!ready || session == null || session.isClosed()) { result.success(false); return; }
            if (action.startsWith("files")) {
                result.success(!watchOnly && !viewOnlyLocked && fileCommand(session, action, args));
                return;
            }
            if (action.equals("shareClipboard")) {
                boolean enabled = bool(args, "enabled");
                if (enabled && (watchOnly || viewOnlyLocked || clipboardManager == null)) {
                    result.success(false);
                    return;
                }
                shareClipboard = enabled;
                updateClipboardMonitor();
                result.success(true);
                return;
            }
            if (action.equals("annotation")) {
                String op = string(args, "action");
                int displayId = args.get("display_id") instanceof Number n ? n.intValue() : selectedDisplay;
                try {
                    JSONObject msg = new JSONObject();
                    msg.put("type", 43);
                    msg.put("action", op);
                    msg.put("display_id", Math.max(0, displayId));
                    if (args.get("color") instanceof Number c) msg.put("color", c.longValue() & 0xFFFFFFFFL);
                    if (args.get("width") instanceof Number w) msg.put("width", w.doubleValue());
                    if (args.get("points") instanceof List<?> pts) {
                        JSONArray arr = new JSONArray();
                        for (Object item : pts) {
                            if (item instanceof List<?> pair && pair.size() == 2 &&
                                    pair.get(0) instanceof Number px && pair.get(1) instanceof Number py) {
                                JSONArray p = new JSONArray();
                                p.put(px.doubleValue());
                                p.put(py.doubleValue());
                                arr.put(p);
                            }
                        }
                        msg.put("points", arr);
                    }
                    result.success(session.sendControlJson(msg.toString()));
                } catch (Exception e) {
                    result.success(false);
                }
                return;
            }
            boolean canManageDisplay = !watchOnly && !viewOnlyLocked && foreground && missingDisplayKey.isEmpty();
            boolean canInput = canManageDisplay && !awaitingDisplay;
            if (accountTrustOnly && (action.equals("display") || action.equals("virtualDisplay")) && !interactive()) {
                result.success(false); return;
            }
            switch (action) {
                case "mouse": {
                    if (!canInput) { result.success(false); return; }
                    int flag = integer(args, "flag", 0, 13);
                    if (flag == 9) { result.success(false); return; } // Desktop relative motion
                    double x = decimal(args, "x"), y = decimal(args, "y");
                    double wheel = optionalDecimal(args, "wheel", 0.0);
                    double dx = optionalDecimal(args, "dx", 0.0);
                    double dy = optionalDecimal(args, "dy", 0.0);
                    if (x < 0 || x > 1 || y < 0 || y > 1 ||
                            Math.abs(wheel) > Integer.MAX_VALUE ||
                            Math.abs(dx) > Integer.MAX_VALUE ||
                            Math.abs(dy) > Integer.MAX_VALUE)
                        throw new IllegalArgumentException("Invalid pointer coordinates");
                    int amount = 0;
                    if (flag == 7 || flag == 8) {
                        double delta = flag == 7
                                ? (wheel != 0.0 ? wheel : dy)
                                : (dx != 0.0 ? dx : wheel);
                        double scaled = delta / 12.0;

                        double prev = flag == 7 ? wheelRemainderY : wheelRemainderX;
                        if (prev * scaled < 0.0) prev = 0.0;
                        double total = prev + scaled;
                        amount = (int)total;
                        double remainder = total - amount;
                        if (amount == 0 && delta != 0.0) {
                            amount = delta > 0.0 ? 1 : -1;
                            remainder = 0.0;
                        }
                        if (flag == 7) wheelRemainderY = remainder;
                        else wheelRemainderX = remainder;
                        if (amount == 0) { result.success(true); return; }
                        session.pointer(pointerX, pointerY, flag, amount);
                        result.success(true);
                        return;
                    }
                    pointerX = (float)x;
                    pointerY = (float)y;
                    if (flag == 1 || flag == 3 || flag == 5 || flag == 10 || flag == 12)
                        heldMouseButtons.add(flag);
                    else if (flag != 0)
                        heldMouseButtons.remove(flag - 1);
                    session.pointer(pointerX, pointerY, flag, amount);
                    result.success(true);
                    return;
                }
                case "key": {
                    if (!canInput) { result.success(false); return; }
                    int code = integer(args, "code", 1, 255);
                    boolean down = bool(args, "down");
                    if (down ? keys.add(code) : keys.remove(code)) session.key(code, down);
                    result.success(true);
                    return;
                }
                case "text":
                    result.success(canInput && session.textEdit(0, string(args, "text")));
                    return;
                case "display": {
                    int index = integer(args, "index", 0, 7);
                    String requestedKey = optionalString(args, "display_key");
                    if (!canManageDisplay || !displays.canSelect(index, requestedKey, accountTrustOnly, virtual.owned)) {
                        result.success(false); return;
                    }
                    releaseInput();
                    selectedDisplay = index;
                    awaitingDisplay = false;
                    session.control(4, index);
                    syncGamepads();
                    if (supportsSubscription && !videoSettings.pending) {
                        initialSettingsResolved = false;
                        reconcileInitialVideoSettings();
                    }
                    event(mapOf("displayName", displays.name(index), "selectedDisplay", index));
                    result.success(true);
                    return;
                }
                case "hdr": {
                    boolean enabled = bool(args, "enabled");
                    if (enabled && !hdrUnavailable.isEmpty()) { result.success(false); return; }
                    if (enabled != hdr.requested()) changeHdr(enabled, "");
                    result.success(true);
                    return;
                }
                case "quality": {
                    if (args.get("trueColor") != null ||
                            (args.containsKey("bitrate") && maxCustomBitrateMbps == 0)) {
                        result.success(false);
                        return;
                    }
                    Integer preset = args.get("preset") == null ? null : integer(args, "preset", 0, 4);
                    Integer fps = args.get("fps") == null ? null : integer(args, "fps", 1, 240);
                    if (preset == null && fps == null) { result.success(false); return; }
                    long request = args.containsKey("bitrate")
                            ? videoSettings.beginSelection(preset, fps,
                                    integer(args, "bitrate", 0, maxCustomBitrateMbps * 1000000),
                                    args.containsKey("width") ? integer(args, "width", 0, 16384) : 0,
                                    args.containsKey("height") ? integer(args, "height", 0, 16384) : 0)
                            : videoSettings.beginSelection(preset, fps);
                    if (request < 0) { result.success(false); return; }
                    if (qualityResult != null) completeQuality(false);
                    cancelInitialSettingsTimeout();
                    initialSettingsPending = false;
                    initialSettingsResolved = true;
                    qualityResult = result;
                    qualityTimeout = () -> {
                        videoSettings.expire(request);
                        publishVideoSettingsState();
                        completeQuality(false);
                    };
                    main.postDelayed(qualityTimeout, 5000);
                    sendVideoSettings(videoSettings.selection, request);
                    return;
                }
                case "audio":
                    audioEnabled = bool(args, "enabled");
                    session.control(2, foreground && audioEnabled ? 1 : 0);
                    result.success(true);
                    return;
                case "privacy": {
                    if (!canInput || privacyResult != null) { result.success(false); return; }
                    RemotePrivacyScreen privacy = session.privacyScreen;
                    desiredPrivacy = bool(args, "enabled");
                    long now = SystemClock.elapsedRealtime();
                    if (!privacy.fresh(now) || !privacy.canToggle(now)) { result.success(false); return; }
                    if (privacy.enabled(now) == desiredPrivacy) { result.success(true); return; }
                    privacyResult = result;
                    privacyTimeout = () -> completePrivacy(false);
                    main.postDelayed(privacyTimeout, 16000);
                    session.togglePrivacy();
                    return;
                }
                case "superScreen": {
                    if (!canInput || !supportsSuperScreen) { result.success(false); return; }
                    boolean enabled = bool(args, "enabled");
                    int w = enabled ? integer(args, "width", 2, 16384) : 0;
                    int h = enabled ? integer(args, "height", 2, 16384) : 0;
                    int fps = enabled ? integer(args, "fps", 1, 240) : 0;
                    long reqId = ++nextControlRequestId;
                    try {
                        JSONObject ss = new JSONObject();
                        ss.put("request_id", reqId);
                        ss.put("enabled", enabled);
                        ss.put("width", w);
                        ss.put("height", h);
                        ss.put("fps", fps);
                        if (enabled) ss.put("refresh_hz", fps);
                        JSONObject msg = new JSONObject();
                        msg.put("type", 39);
                        msg.put("super_screen", ss);
                        boolean ok = session.sendControlJson(msg.toString());
                        if (ok) {
                            superScreenPending = true;
                            superScreenError = "";
                            event(displayCapabilitiesState());
                        }
                        result.success(ok);
                    } catch (Exception e) {
                        result.success(false);
                    }
                    return;
                }
                case "launchApp": {
                    if (viewOnlyLocked) { result.success(false); return; }
                    String app = string(args, "application").trim();
                    if (app.isEmpty()) { result.success(false); return; }
                    long reqId = args.get("request_id") instanceof Number
                            ? integer(args, "request_id", 1, Integer.MAX_VALUE)
                            : ++nextControlRequestId;
                    try {
                        JSONObject arguments = new JSONObject();
                        arguments.put("operation", "launch");
                        arguments.put("application", app);
                        JSONObject msg = new JSONObject();
                        msg.put("type", "automation");
                        msg.put("version", 1);
                        msg.put("id", reqId);
                        msg.put("method", "desktop");
                        msg.put("arguments", arguments);
                        result.success(session.sendControlJson(msg.toString()));
                    } catch (Exception e) {
                        result.success(false);
                    }
                    return;
                }
                case "listInstalledApps": {
                    if (viewOnlyLocked) { result.success(false); return; }
                    long reqId = integer(args, "request_id", 1, Integer.MAX_VALUE);
                    if (reqId <= 0) reqId = ++nextControlRequestId;
                    int offset = integer(args, "offset", 0, 100000);
                    int limit = integer(args, "limit", 1, 500);
                    boolean includeIcons = bool(args, "include_icons");
                    int iconSize = integer(args, "icon_size", 16, 128);
                    try {
                        JSONObject arguments = new JSONObject();
                        arguments.put("operation", "list_installed_apps");
                        arguments.put("offset", offset);
                        arguments.put("limit", limit);
                        arguments.put("include_icons", includeIcons);
                        if (includeIcons) arguments.put("icon_size", iconSize);
                        JSONObject msg = new JSONObject();
                        msg.put("type", "automation");
                        msg.put("version", 1);
                        msg.put("id", reqId);
                        msg.put("method", "desktop");
                        msg.put("arguments", arguments);
                        result.success(session.sendControlJson(msg.toString()));
                    } catch (Exception e) {
                        result.success(false);
                    }
                    return;
                }
                case "superScreenDisconnect": {
                    if (!canInput) { result.success(false); return; }
                    boolean keep = bool(args, "keep");
                    long reqId = ++nextControlRequestId;
                    try {
                        JSONObject ss = new JSONObject();
                        ss.put("request_id", reqId);
                        ss.put("keep_on_disconnect", keep);
                        JSONObject msg = new JSONObject();
                        msg.put("type", 41);
                        msg.put("super_screen", ss);
                        result.success(session.sendControlJson(msg.toString()));
                    } catch (Exception e) {
                        result.success(false);
                    }
                    return;
                }
                case "virtualDisplay": {
                    if (!canManageDisplay || !supportsSessionVirtualDisplay || virtual.pending != 0) {
                        result.success(false); return;
                    }
                    boolean create = bool(args, "create");
                    String displayKey = optionalString(args, "display_key");
                    if (displayKey.isEmpty()) displayKey = optionalString(args, "displayKey");
                    if (!create && displayKey.isEmpty() && !virtual.owned.isEmpty()) {
                        displayKey = virtual.owned.get(virtual.owned.size() - 1);
                    }
                    if (create ? virtual.owned.size() >= virtualDisplayLimit : !virtual.owned.contains(displayKey)) {
                        result.success(false); return;
                    }
                    long reqId = ++nextControlRequestId;
                    try {
                        JSONObject vd = new JSONObject();
                        vd.put("request_id", reqId);
                        vd.put("create", create);
                        vd.put("display_key", create ? "" : displayKey);
                        if (args.containsKey("mode")) {
                            if (!create || !(args.get("mode") instanceof List<?> mode)
                                    || (!virtualModes.contains(mode)
                                        && !(supportsNativeVirtualMode && VirtualDisplays.nativeMode(mode)))) {
                                result.success(false); return;
                            }
                            vd.put("mode", new JSONArray(mode));
                        }
                        JSONObject msg = new JSONObject();
                        msg.put("type", 32);
                        msg.put("virtual_display", vd);
                        boolean ok = session.sendControlJson(msg.toString());
                        if (ok) {
                            virtual.pending = reqId;
                            virtual.release = create ? "" : displayKey;
                            main.postDelayed(virtualDisplayTimeout, create ? 35000L : 17000L);
                            virtual.error = "";
                            event(displayCapabilitiesState());
                        }
                        result.success(ok);
                    } catch (Exception e) {
                        result.success(false);
                    }
                    return;
                }
                case "power": {
                    if (!canInput) { result.success(false); return; }
                    String op = optionalString(args, "op");
                    if (op.isEmpty()) op = optionalString(args, "action");
                    int flag = "lock".equals(op) ? 1 : "shutdown".equals(op) ? 2 : "reboot".equals(op) ? 3 : -1;
                    if (flag < 0) { result.success(false); return; }
                    try {
                        JSONObject sc = new JSONObject();
                        sc.put("flag", flag);
                        JSONObject msg = new JSONObject();
                        msg.put("type", 6);
                        msg.put("service_command", sc);
                        result.success(session.sendControlJson(msg.toString()));
                    } catch (Exception e) {
                        result.success(false);
                    }
                    return;
                }
                default:
                    result.success(false);
            }
        }

        Map<String, Object> displayCapabilitiesState() {
            Map<String, Object> ss = new HashMap<>();
            ss.put("supported", supportsSuperScreen);
            ss.put("enabled", superScreenEnabled);
            ss.put("active", superScreenActive);
            ss.put("pending", superScreenPending);
            ss.put("error", superScreenError);
            ss.put("width", superScreenWidth);
            ss.put("height", superScreenHeight);
            ss.put("fps", superScreenFps);
            Map<String, Object> out = new HashMap<>();
            out.put("displayCount", displays.count);
            out.put("display_sources", displays.sources());
            out.put("can_create_virtual_display", supportsSessionVirtualDisplay);
            out.put("virtual_display_limit", virtualDisplayLimit);
            out.put("virtual_display_modes", new ArrayList<>(virtualModes));
            out.put("supports_native_virtual_mode", supportsNativeVirtualMode);
            out.put("owned_virtual_key", virtual.owned.isEmpty() ? null : virtual.owned.get(virtual.owned.size() - 1));
            out.put("owned_virtual_keys", new ArrayList<>(virtual.owned));
            out.put("virtual_display_pending", virtual.pending != 0);
            out.put("virtual_display_error", virtual.error);
            out.put("super_screen", ss);
            return out;
        }

        void completeQuality(boolean accepted) {
            if (qualityTimeout != null) main.removeCallbacks(qualityTimeout);
            qualityTimeout = null;
            if (accepted) emit("mobilePreviewState", mapOf("settings", mobileSettings()));
            if (qualityResult != null) qualityResult.success(accepted);
            qualityResult = null;
        }
        void completePrivacy(boolean accepted) {
            if (privacyTimeout != null) main.removeCallbacks(privacyTimeout);
            privacyTimeout = null;
            if (privacyResult != null) privacyResult.success(accepted);
            privacyResult = null;
        }
        void finish(String status, String code, boolean rejected) {
            finish(status, code, rejected, null);
        }

        void finish(String status, String code, boolean rejected, String reason) {
            if (!current()) return;
            main.removeCallbacks(previewTick);
            main.removeCallbacks(virtualDisplayTimeout);
            clearDisplayRecovery();
            cancelInitialSettingsTimeout();
            finishing = true;
            main.removeCallbacks(hdrTimeout);
            if (hdrView != null) hdrView.setHdr(false);
            hdrView = null;
            hdrSurface = null;
            files.close(session);
            updateClipboardMonitor();
            capturePreview();
            releaseInput();
            if (session != null) session.detachSurfaceSync();
            if (producer != null) {
                producer.setCallback(null);
                producer.release();
                producer = null;
            }
            if (session != null) session.close();
            session = null;
            password = "";
            completeQuality(false);
            completePrivacy(false);
            String detail = reason == null ? "" : reason.trim();
            if (connectionResult != null) {
                connectionResult.error(
                    code,
                    !detail.isEmpty()
                        ? detail
                        : (rejected ? "The remote access password was rejected" : "The remote connection did not complete"),
                    null
                );
                connectionResult = null;
            }
            java.util.HashMap<String, Object> payload = new java.util.HashMap<>();
            payload.put("status", status);
            if ("host_disconnect".equals(code)) payload.put("host_disconnected", true);
            payload.put("credentialRejected", rejected);
            if (!detail.isEmpty()) payload.put("error", detail);
            event(payload);
            viewer = null;
        }
    }

    // Stream IDs are stable slots. A compact resolution list can describe slots 0 and 7.
    static final class DisplaySlots {
        JSONArray bounds = new JSONArray();
        private final JSONObject[] resolutions = new JSONObject[8];
        int count;

        void update(JSONObject message) {
            JSONArray list = message.optJSONArray("displays");
            JSONArray modes = message.optJSONArray("display_resolutions");
            if (list != null) bounds = list;
            count = Math.min(resolutions.length, bounds.length());
            java.util.Arrays.fill(resolutions, null);
            if (modes == null) return;
            for (int i = 0; i < modes.length(); i++) {
                JSONObject mode = modes.optJSONObject(i);
                if (mode == null) continue;
                int slot = mode.optInt("display_id", i);
                if (slot < 0 || slot >= resolutions.length) continue;
                resolutions[slot] = mode;
                count = Math.max(count, slot + 1);
            }
        }

        boolean has(int slot) {
            if (slot < 0 || slot >= count) return false;
            if (resolutions[slot] != null) return true;
            JSONObject d = bounds.optJSONObject(slot);
            if (d == null) return bounds.opt(slot) instanceof String name && !name.isEmpty();
            if (!d.has("right")) return !d.optString("name").isEmpty();
            return d.optInt("right") > d.optInt("left") &&
                    (!d.has("bottom") || d.optInt("bottom") > d.optInt("top"));
        }

        enum Pin { PRESENT, MISSING, REPLACED }

        Pin checkPin(int slot, String key, boolean owned) {
            if (!owned || key.isEmpty()) return Pin.REPLACED;
            JSONObject current = has(slot) ? resolutions[slot] : null;
            if (current == null) return Pin.MISSING;
            if (Boolean.FALSE.equals(current.opt("is_virtual"))) return Pin.REPLACED;
            if (current.optString("display_key", "").isEmpty()) return Pin.MISSING;
            return matches(slot, key) ? Pin.PRESENT : Pin.REPLACED;
        }

        boolean canSelect(int slot, String key, boolean invited, List<String> owned) {
            if (key.isEmpty()) return !invited && has(slot);
            return checkPin(slot, key, owned.contains(key)) == Pin.PRESENT;
        }

        boolean matches(int slot, String key) {
            return has(slot) && resolutions[slot] != null &&
                    key.equals(resolutions[slot].optString("display_key"));
        }

        String name(int slot) {
            JSONObject d = bounds.optJSONObject(slot);
            if (d != null) return d.optString("name", "");
            return bounds.opt(slot) instanceof String name ? name : "";
        }

        List<Map<String, Object>> sources() {
            List<Map<String, Object>> sources = new ArrayList<>();
            for (int i = 0; i < count; i++) {
                if (!has(i)) continue;
                JSONObject r = resolutions[i];
                Map<String, Object> item = new HashMap<>();
                item.put("display_id", i);
                item.put("name", name(i));
                if (r != null) {
                    String key = r.optString("display_key", "");
                    if (!key.isEmpty()) {
                        item.put("display_key", key);
                        item.put("mode_key", key);
                    }
                    if (r.has("is_virtual") && !r.isNull("is_virtual")) {
                        item.put("is_virtual", r.optBoolean("is_virtual"));
                    }
                    int sp = r.optInt("scale_percent", 0);
                    if (sp > 0) item.put("scale_percent", sp);
                }
                sources.add(item);
            }
            return sources;
        }
    }

    static final class VirtualDisplays {
        static boolean nativeMode(List<?> mode) {
            return mode.size() == 3 && mode.get(0) instanceof Integer w
                    && mode.get(1) instanceof Integer h && mode.get(2) instanceof Integer hz
                    && w >= 800 && w <= 5120 && h >= 600 && h <= 2880 && w >= h && w <= 3 * h
                    && (w & 1) == 0 && (h & 1) == 0 && hz >= 30 && hz <= 144;
        }

        final List<String> owned = new ArrayList<>();
        long pending;
        String release = "", error = "";

        boolean receive(JSONObject status, Map<String, Object> delta) {
            long request = status.optLong("request_id", -1);
            boolean accepted = status.optBoolean("accepted");
            boolean create = status.optBoolean("create");
            String key = status.optString("display_key", "");
            if (status.optBoolean("restored")) {
                if (request != 0 || !accepted || !create || key.isEmpty() || owned.size() >= 4 ||
                        owned.contains(key)) return false;
                owned.add(key);
                return true;
            }
            if (pending == 0 || request != pending || create != release.isEmpty() ||
                    (!create && !release.equals(key))) return false;
            pending = 0;
            if (!accepted || key.isEmpty() || (create && (owned.contains(key) || owned.size() >= 4))) {
                error = "virtual_rejected";
                return true;
            }
            error = "";
            if (create) {
                owned.add(key);
                // Keep this key on the completion event only, never in a later snapshot.
                delta.put("created_virtual_key", key);
            } else {
                owned.remove(key);
            }
            return true;
        }
    }

    private abstract static class Listener implements NativeSession.Listener {
        @Override public void status(String message) { }
        @Override public void connected() { }
        @Override public void ended(String reason) { }
        @Override public void data(JSONObject message) { }
        @Override public void videoSize(int width, int height, boolean hdr) { }
        @Override public void clipboard(String text) { }
        @Override public void statistics(RemoteNetworkStatistics.Snapshot value) { }
    }

    private static String codecLabel(String name) {
        String value = name.toLowerCase(java.util.Locale.ROOT);
        if (value.contains("h.265") || value.contains("h265") || value.contains("hevc")) return "H.265";
        if (value.contains("h.264") || value.contains("h264") || value.contains("avc")) return "H.264";
        if (value.contains("av1")) return "AV1";
        if (value.contains("vp9")) return "VP9";
        if (value.contains("vp8")) return "VP8";
        return "";
    }

    private static boolean hardwareCodec(String name) {
        String value = name.toLowerCase(java.util.Locale.ROOT);
        if (value.contains("software") || value.contains(", sw") || value.contains("x265") ||
                value.contains("x264") || value.contains("ffmpeg (") || value.contains("openh264") ||
                value.contains("libvpx")) return false;
        return value.contains("ffmpeg hardware") || value.contains("dxva2") || value.contains("cuda") ||
                value.contains("videotoolbox") || value.contains("nvenc") || value.contains("nvdec") ||
                value.contains("mediacodec") || value.contains("d3d11va") || value.contains("vaapi") ||
                value.contains("va-api") || value.contains("qsv") || value.contains("amf") ||
                value.contains("ohcodec") || (value.contains("media foundation") && value.contains(", hw"));
    }

    private static String endpointIp(String endpoint) {
        if (endpoint.startsWith("[")) {
            int end = endpoint.indexOf(']');
            if (end >= 0) return endpoint.substring(1, end);
        }
        int colon = endpoint.indexOf(':');
        if (colon >= 0 && endpoint.indexOf(':', colon + 1) < 0 && endpoint.substring(0, colon).contains("."))
            return endpoint.substring(0, colon);
        return endpoint;
    }

    static HashMap<String, Object> mapOf(Object... kv) {
        HashMap<String, Object> result = new HashMap<>();
        for (int i = 0; i < kv.length; i += 2)
            result.put((String)kv[i], kv[i + 1]);
        return result;
    }

    private static Map<?, ?> arguments(MethodCall call) {
        if (call.arguments instanceof Map<?, ?> args) return args;
        throw new IllegalArgumentException("Expected method arguments");
    }
    private static String string(Map<?, ?> args, String key) {
        if (args.get(key) instanceof String value) return value;
        throw new IllegalArgumentException("Expected " + key + " string");
    }
    private static String optionalString(Map<?, ?> args, String key) {
        return args.get(key) == null ? "" : string(args, key).trim();
    }
    private static boolean bool(Map<?, ?> args, String key) {
        if (args.get(key) instanceof Boolean value) return value;
        throw new IllegalArgumentException("Expected " + key + " boolean");
    }
    private static long whole(Map<?, ?> args, String key, long min, long max) {
        if (args.get(key) instanceof Number number) {
            long value = number.longValue();
            if (Double.isFinite(number.doubleValue()) && number.doubleValue() == (double)value && value >= min && value <= max)
                return value;
        }
        throw new IllegalArgumentException("Invalid " + key + " integer");
    }
    private static int integer(Map<?, ?> args, String key, int min, int max) {
        return (int)whole(args, key, min, max);
    }
    private static double decimal(Map<?, ?> args, String key) {
        if (args.get(key) instanceof Number value && Double.isFinite(value.doubleValue())) return value.doubleValue();
        throw new IllegalArgumentException("Invalid " + key + " number");
    }
    private static double optionalDecimal(Map<?, ?> args, String key, double fallback) {
        Object value = args.get(key);
        if (value == null) return fallback;
        if (value instanceof Number number && Double.isFinite(number.doubleValue())) return number.doubleValue();
        throw new IllegalArgumentException("Invalid " + key + " number");
    }
}
