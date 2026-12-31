package cn.crossdesk.mobile;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.net.ConnectivityManager;
import android.net.LinkAddress;
import android.net.LinkProperties;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.os.Handler;
import android.os.Looper;
import android.util.Base64;
import android.util.AtomicFile;
import android.view.PixelCopy;
import android.view.Surface;
import org.json.JSONArray;
import org.json.JSONObject;
import java.io.File;
import java.io.ByteArrayInputStream;
import java.io.FileOutputStream;
import java.net.Inet6Address;
import java.net.InetAddress;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.security.KeyStore;
import java.security.MessageDigest;
import java.security.cert.CertificateFactory;
import java.security.cert.X509Certificate;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.Executors;
import java.util.function.Consumer;
import javax.net.ssl.TrustManager;
import javax.net.ssl.TrustManagerFactory;
import javax.net.ssl.X509TrustManager;

final class NativeSession implements AutoCloseable {
    static final int MAX_CLIPBOARD_BYTES = 128 * 1024;
    static { System.loadLibrary("crossdesk_android"); }
    interface Listener {
        void status(String message);
        void connected();
        void ended(String reason);
        default void hostDisconnected() { ended(L10n.tr("远端已关闭连接")); }
        void data(JSONObject message);
        void videoSize(int width, int height, boolean hdr);
        default void videoSize(int width, int height, boolean hdr, int display) {
            videoSize(width, height, hdr);
        }
        default void wallpaperPreview(byte[] jpeg) { }
        default void cursor(byte[] packet) { }
        void clipboard(String text);
        void statistics(RemoteNetworkStatistics.Snapshot value);
        default void fileTransfer(String name,double progress,boolean sending,File received) { }
        default void controlFeedback(String message) { }
        default void privacyChanged() { }
        default void displayResolutionFailed(long requestId) { }
        default void authenticating() { }
        default void signaling(int state, String deviceId) { }
        default void signalingEnded(String reason) { ended(reason); }
        default void presence(JSONObject message) { }
        default void displayInvite(JSONObject invite) { }
        default void controlActivity(JSONObject activity) { }
        default void passwordRejected(String reason) { ended(reason); }
        default void connectionState(int state) { status(L10n.tr("正在建立安全连接…")); }
    }
    // Serializes all peer creation/API calls/destruction, including across activities.
    static final ScheduledExecutorService RTC = Executors.newSingleThreadScheduledExecutor(r -> new Thread(r, "CrossDesk RTC"));
    private final Handler main = new Handler(Looper.getMainLooper());
    private final Context context;
    private volatile Listener listener;
    private final SecretStore secrets;
    private final RemoteResolutionStore resolutionStore;
    private final String host, scope;
    private final String customCaPath;
    private final boolean direct, accountTrustOnly;
    private final String remote;
    private String password, identity = "", localDeviceId = "";
    private volatile String publicDeviceId = "";
    private final String appVersion = BuildConfig.RELEASE_VERSION;
    private final int port;
    private long handle;
    private volatile long activeHandle;
    private final Object surfaceLock = new Object();
    private volatile long surfaceGeneration;
    private volatile boolean signalReady;
    private boolean joining, started;
    private String connectionMode = "auto";
    private int ipFamily;
    void setIpFamily(int value) { ipFamily = value; }
    void setConnectionMode(String mode) { connectionMode = mode; }
    private volatile boolean connected, supportsTextInput;
    private volatile boolean watchOnly;
    private volatile boolean dataOnly;
    void setDataOnly() { dataOnly = true; }
    final RemotePrivacyScreen privacyScreen = new RemotePrivacyScreen();
    private int signalState;
    private volatile long signalGeneration;
    private boolean presenceRequested;
    private volatile boolean closed;
    private Surface surface;
    private volatile AudioPlayer audio;
    private final SessionDocuments documents;
    private volatile long sendingFileId;
    private long receivingFileId;
    private final Runnable fileTick=new Runnable(){public void run(){
        execute(()->{boolean sending=connected&&handle!=0&&nPumpFiles(handle);if(!closed)main.postDelayed(this,sending?10:1000);});
    }};
    private final RemoteNetworkStatistics networkStatistics=new RemoteNetworkStatistics();
    private final Runnable statisticsTick=new Runnable(){public void run(){
        if(closed)return;
        privacyScreen.tick(android.os.SystemClock.elapsedRealtime());
        listener.privacyChanged();
        listener.statistics(networkStatistics.snapshot(RemoteNetworkStatistics.now()));
        if(!closed)main.postDelayed(this,1000);
    }};
    private final Runnable timeout;

    NativeSession(Context context, String host, int port, String remote, String password, Listener listener) {
        this(context, host, port, remote, password, null, listener);
    }
    NativeSession(Context context, String host, int port, String remote, String password, String customCaPath, Listener listener) {
        this(context, host, port, remote, password, customCaPath, false, listener);
    }
    NativeSession(Context context, String host, int port, String remote, String password, String customCaPath,
                  boolean accountTrustOnly, Listener listener) {
        if (accountTrustOnly && (remote.isEmpty() || remote.contains(":") || remote.contains("@") || !password.isEmpty()))
            throw new IllegalArgumentException("Device trust requires a device ID and no password");
        this.accountTrustOnly = accountTrustOnly;
        this.context = context.getApplicationContext(); this.listener = listener;
        this.host = host; this.port = port; this.remote = remote; this.password = password;
        File trusted = host.isEmpty() ? null : trustedCertFile(this.context, host, port);
        this.customCaPath = customCaPath != null && !customCaPath.isEmpty() ? customCaPath
                : trusted != null && trusted.isFile() ? trusted.getAbsolutePath() : "";
        timeout = () -> fail(remote.isEmpty() ? L10n.tr("服务器连接超时，请检查服务器地址和网络")
                : L10n.tr("连接超时，请检查设备 ID、服务器及远端在线状态"));
        direct = remote.contains(":");
        scope = host.toLowerCase(java.util.Locale.ROOT) + ":" + port;
        secrets = new SecretStore(this.context);
        resolutionStore = new RemoteResolutionStore(this.context);
        documents = new SessionDocuments(this.context);
    }
    void start() {
        if (started || closed) return;
        started = true;
        main.postDelayed(timeout, 40000);
        execute(() -> {
            try {
                boolean controllerOnly = !remote.isEmpty();
                identity = controllerOnly ? "" : secrets.get(scope);
                String certificates = controllerOnly ? "" : exportTrust().getAbsolutePath();
                File logs = new File(context.getNoBackupFilesDir(), "logs");
                if (!logs.isDirectory() && !logs.mkdirs()) throw new IllegalStateException("Log directory unavailable");
                refreshLocalInterfaces(context);
                handle = nCreate(this, host, port, identity, logs.getAbsolutePath(), certificates, trustKey(context), controllerOnly, controllerLabel(context));
                if (handle == 0) { fail(L10n.tr("原生连接初始化失败")); return; }
                synchronized (surfaceLock) {
                    if (closed) { nDestroy(handle); handle = 0; return; }
                    activeHandle = handle;
                    if (surface != null && surface.isValid()) nSurface(handle, surface);
                }
                nFileDirectory(handle,new File(documents.directory,"received").getAbsolutePath());
                if (direct) join(localDeviceId);
            } catch (Exception | LinkageError error) { fail(L10n.tr("安全存储或证书初始化失败，请重试或清除应用数据")); }
        });
    }
    void setLocalDeviceId(String deviceId) { localDeviceId = deviceId; }
    void connectAs(String deviceId) {
        if (!direct && !remote.isEmpty() && !deviceId.isEmpty()) execute(() -> join(deviceId));
    }
    // The same RTC executor serializes this hint with nCreate/nConnect and
    // nDestroy. Never use it on LAN peers or an established media session.
    void resumeSignal() {
        if (direct || !started || closed || connected) return;
        execute(() -> {
            if (handle == 0 || connected) return;
            refreshLocalInterfaces(context);
            int action = nResumeSignal(handle);
            if (action > 0) android.util.Log.i("FarlinkSignal",
                    (remote.isEmpty() ? "identity" : "viewer") +
                    (action == 1 ? " retry_woken" : " heartbeat_requested"));
        });
    }
    boolean isClosed() { return closed; }
    boolean identityOnline(String id) {
        return remote.isEmpty() && !closed && signalReady && !id.isEmpty() && id.equals(publicDeviceId);
    }
    // Called only on RTC, shared by every foreground/background session and UI export.
    // This key belongs to the installation, not to a signaling server or login ID.
    private static String trustKey(Context context) throws Exception {
        SecretStore store = new SecretStore(context);
        var preferences = context.getSharedPreferences("settings", Context.MODE_PRIVATE);
        String seed = store.get("device-trust:v1");
        if (seed.isEmpty()) {
            if (preferences.getBoolean("deviceTrustInitialized", false))
                throw new IllegalStateException("Device signing identity missing");
            seed = nGenerateTrustKey();
            if (seed == null) throw new IllegalStateException("Device signing identity unavailable");
            store.put("device-trust:v1", seed);
        }
        if (!preferences.edit().putBoolean("deviceTrustInitialized", true).commit())
            throw new IllegalStateException("Device signing identity marker unavailable");
        return seed;
    }
    // Labels shared with the host must be valid UTF-8 even when Android's
    // device name contains emoji. Pass standard UTF-8 bytes through JNI.
    static byte[] controllerLabel(Context context) {
        String name = null;
        try {
            name = android.provider.Settings.Global.getString(context.getContentResolver(),
                    android.provider.Settings.Global.DEVICE_NAME);
        } catch (SecurityException ignored) { }
        if (name == null || name.trim().isEmpty()) name = android.os.Build.MODEL;
        if (name == null || name.trim().isEmpty()) name = "Android";
        StringBuilder clean = new StringBuilder();
        int bytes = 0;
        for (int i = 0; i < name.length();) {
            int cp = name.codePointAt(i);
            i += Character.charCount(cp);
            if (Character.isISOControl(cp) || Character.getType(cp) == Character.FORMAT) continue;
            bytes += cp < 128 ? 1 : cp < 2048 ? 2 : cp < 65536 ? 3 : 4;
            if (bytes > 63) break;
            clean.appendCodePoint(cp);
        }
        String label = clean.toString().trim();
        return (label.isEmpty() ? "Android" : label).getBytes(java.nio.charset.StandardCharsets.UTF_8);
    }

    static void pairingInfo(Context context, String deviceId, java.util.function.Consumer<JSONObject> completed) {
        Context app = context.getApplicationContext();
        RTC.execute(() -> {
            JSONObject info = null;
            try { info = new JSONObject(nTrustInfo(trustKey(app), deviceId.split("@", 2)[0], controllerLabel(app))); }
            catch (Exception ignored) { }
            JSONObject result = info;
            new Handler(Looper.getMainLooper()).post(() -> completed.accept(result));
        });
    }
    static JSONObject signAccountBind(Context context, String username, String deviceId, long timestamp) throws Exception {
        Context app = context.getApplicationContext();
        return RTC.submit(() -> {
            byte[] proof = nSignAccountBind(trustKey(app), username.getBytes(StandardCharsets.UTF_8),
                    deviceId.getBytes(StandardCharsets.UTF_8), timestamp);
            if (proof == null) throw new IllegalStateException("Device signing identity unavailable");
            return new JSONObject(new String(proof, StandardCharsets.UTF_8));
        }).get();
    }
    // UI callbacks run on the main thread. A service-owned state can replace
    // the Activity listener without recreating either native peer.
    void setListener(Listener value) { listener = java.util.Objects.requireNonNull(value); }
    private void publishSignaling() {
        int state = signalState;
        // Only expose the public device ID, never the identity's @password suffix.
        String deviceId = identity.split("@", 2)[0];
        publicDeviceId = deviceId;
        ui(() -> listener.signaling(state, deviceId));
    }
    private File exportTrust() throws Exception {
        return exportTrust(context);
    }
    private static File exportTrust(Context context) throws Exception {
        TrustManagerFactory factory = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm());
        factory.init((KeyStore) null);
        StringBuilder pem = new StringBuilder();
        for (TrustManager manager : factory.getTrustManagers()) {
            if (manager instanceof X509TrustManager trust) {
                for (X509Certificate certificate : trust.getAcceptedIssuers()) {
                    pem.append("-----BEGIN CERTIFICATE-----\n")
                            .append(Base64.encodeToString(certificate.getEncoded(), Base64.NO_WRAP))
                            .append("\n-----END CERTIFICATE-----\n");
                }
            }
        }
        if (pem.length() == 0) throw new IllegalStateException("Empty Android trust store");
        File output = new File(context.getNoBackupFilesDir(), "trusted-roots.pem");
        Files.write(output.toPath(), pem.toString().getBytes(StandardCharsets.US_ASCII));
        return output;
    }
    static String inspectServerCertificate(String host, int port, String customCaPath) {
        return nInspectServerCertificate(host, port, customCaPath);
    }
    static String inspectServerCertificate(Context context, String host, int port, String customCaPath) throws Exception {
        Context app = context.getApplicationContext();
        return RTC.submit(() -> {
            File roots = exportTrust(app);
            android.system.Os.setenv("SSL_CERT_FILE", roots.getAbsolutePath(), true);
            return inspectServerCertificate(host, port, customCaPath);
        }).get();
    }
    static File trustedCertFile(Context context, String host, int port) {
        String normalized = host.trim().toLowerCase(java.util.Locale.ROOT);
        if (normalized.startsWith("[") && normalized.endsWith("]"))
            normalized = normalized.substring(1, normalized.length() - 1);
        byte[] bytes = normalized.getBytes(StandardCharsets.UTF_8);
        if (bytes.length == 0 || bytes.length > 255 || normalized.indexOf('\0') >= 0 || port < 1 || port > 65535)
            throw new IllegalArgumentException("Invalid certificate endpoint");
        StringBuilder name = new StringBuilder();
        final char[] hex = "0123456789ABCDEF".toCharArray();
        for (byte value : bytes) {
            int ch = value & 255;
            if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '-' || ch == '_')
                name.append((char)ch);
            else name.append('%').append(hex[ch >>> 4]).append(hex[ch & 15]);
        }
        return new File(new File(context.getNoBackupFilesDir(), "trusted-server-certs"), name + "_" + port + ".pem");
    }
    private static X509Certificate certificate(byte[] pem) throws Exception {
        return (X509Certificate)CertificateFactory.getInstance("X.509").generateCertificate(new ByteArrayInputStream(pem));
    }
    private static String fingerprint(X509Certificate certificate) throws Exception {
        byte[] digest = MessageDigest.getInstance("SHA-256").digest(certificate.getEncoded());
        StringBuilder value = new StringBuilder(digest.length * 3 - 1);
        final char[] hex = "0123456789ABCDEF".toCharArray();
        for (byte b : digest) {
            if (value.length() != 0) value.append(':');
            value.append(hex[(b & 255) >>> 4]).append(hex[b & 15]);
        }
        return value.toString();
    }
    static String trustedCertFingerprint(String path) throws Exception {
        return path == null || path.isEmpty() ? "" : fingerprint(certificate(Files.readAllBytes(new File(path).toPath())));
    }
    static String saveTrustedCert(Context context, String host, int port, String expectedSha256, String pem) throws Exception {
        X509Certificate leaf = certificate(pem.getBytes(StandardCharsets.US_ASCII));
        String actual = fingerprint(leaf);
        String expected = expectedSha256.trim().replace(":", "").toUpperCase(java.util.Locale.ROOT);
        if (!expected.matches("[0-9A-F]{64}") || !MessageDigest.isEqual(
                expected.getBytes(StandardCharsets.US_ASCII), actual.replace(":", "").getBytes(StandardCharsets.US_ASCII)))
            throw new IllegalArgumentException("Certificate fingerprint does not match");
        File file = trustedCertFile(context, host, port);
        File directory = file.getParentFile();
        if (!directory.isDirectory() && !directory.mkdirs()) throw new IllegalStateException("Certificate directory unavailable");
        byte[] canonicalPem = ("-----BEGIN CERTIFICATE-----\n" + Base64.encodeToString(leaf.getEncoded(), Base64.NO_WRAP)
                + "\n-----END CERTIFICATE-----\n").getBytes(StandardCharsets.US_ASCII);
        AtomicFile output = new AtomicFile(file);
        FileOutputStream stream = output.startWrite();
        try {
            stream.write(canonicalPem);
            output.finishWrite(stream);
        } catch (Exception error) {
            output.failWrite(stream);
            throw error;
        }
        return file.getAbsolutePath();
    }
    static void clearTrustedCert(Context context, String host, int port) throws Exception {
        Files.deleteIfExists(trustedCertFile(context, host, port).toPath());
    }
    private void execute(Runnable task) {
        RTC.execute(() -> {
            if (closed) return;
            try { task.run(); }
            catch (LinkageError error) { fail(L10n.tr("原生连接初始化失败")); }
        });
    }
    private void ui(Runnable task) { main.post(() -> { if (!closed) task.run(); }); }
    private void fail(String reason) {
        ui(() -> {
            if (remote.isEmpty()) listener.signalingEnded(reason);
            else listener.ended(reason);
            close();
        });
    }
    // RTC-only. Android hosting borrows the already logged-in identity; a
    // credential is returned only for an explicit, foreground reveal request.
    long hostHandle() { return !closed && remote.isEmpty() ? handle : 0; }
    String hostPassword() {
        int delimiter = identity.indexOf('@');
        return hostHandle() != 0 && signalReady && delimiter > 0
                ? identity.substring(delimiter + 1) : "";
    }
    // Host and viewer can start concurrently. Publish one coherent set and
    // never retain a stale handle after a disconnect or permission failure.
    static synchronized void refreshLocalInterfaces(Context context) {
        try {
            ConnectivityManager cm =
                (ConnectivityManager) context.getSystemService(Context.CONNECTIVITY_SERVICE);
            if (cm == null) {
                clearIceNetworks();
                return;
            }
            List<String> addresses = new ArrayList<>();
            Network active = cm.getActiveNetwork();
            NetworkCapabilities caps = active == null ? null : cm.getNetworkCapabilities(active);
            boolean bindDefault = caps != null && caps.hasCapability(NetworkCapabilities.NET_CAPABILITY_NOT_VPN);
            List<String> activeAddresses = new ArrayList<>();
            for (Network network : cm.getAllNetworks()) {
                LinkProperties props = cm.getLinkProperties(network);
                if (props == null) continue;
                String ifaceName = props.getInterfaceName();
                for (LinkAddress linkAddr : props.getLinkAddresses()) {
                    InetAddress addr = linkAddr.getAddress();
                    if (addr == null || addr.isLoopbackAddress() ||
                        addr.isAnyLocalAddress() || addr.isMulticastAddress()) {
                        continue;
                    }
                    String hostAddr = addr.getHostAddress();
                    if (hostAddr == null || hostAddr.isEmpty()) continue;
                    if (addr instanceof Inet6Address v6) {
                        int pct = hostAddr.indexOf('%');
                        if (!v6.isLinkLocalAddress()) {
                            if (pct >= 0) hostAddr = hostAddr.substring(0, pct);
                        } else if (pct < 0) {
                            int scopeId = v6.getScopeId();
                            if (scopeId > 0) hostAddr = hostAddr + "%" + scopeId;
                            else if (ifaceName != null && !ifaceName.isEmpty()) hostAddr = hostAddr + "%" + ifaceName;
                        }
                    }
                    addresses.add(hostAddr);
                    if (bindDefault && network.equals(active) && !addr.isLinkLocalAddress())
                        activeAddresses.add(hostAddr);
                }
            }
            nSetDefaultIceNetwork(bindDefault ? active.getNetworkHandle() : 0L,
                    activeAddresses.toArray(new String[0]));
            nSetLocalInterfaces(addresses.toArray(new String[0]));
        } catch (LinkageError | RuntimeException ignored) { clearIceNetworks(); }
    }
    private static void clearIceNetworks() {
        try {
            nSetDefaultIceNetwork(0L, new String[0]);
            nSetLocalInterfaces(new String[0]);
        } catch (LinkageError | RuntimeException ignored) { }
    }
    private void join(String deviceId) {
        if (handle == 0 || joining) return;
        joining = true;
        refreshLocalInterfaces(context);
        if (!nConnect(handle, deviceId, remote, password, connectionMode, accountTrustOnly, ipFamily)) fail(L10n.tr("无法发起远程连接"));
        password = "";
    }
    // Called on arbitrary native callback threads; borrowed payloads were copied by JNI.
    // Keep one pending motion, independent of the RTC command queue. Artwork
    // changes stay ordered and are never superseded by a position heartbeat.
    private final java.util.concurrent.atomic.AtomicReference<byte[]> latestMotion =
            new java.util.concurrent.atomic.AtomicReference<>();

    @SuppressWarnings("unused") private void onNativeEvent(int type, byte[] bytes) {
        if (type == 15 || type == 16) {
            if (closed || remote.isEmpty()) return;
            if (type == 16) {
                ui(() -> listener.cursor(bytes));
            } else if (latestMotion.getAndSet(bytes) == null) {
                ui(() -> {
                    final byte[] sample = latestMotion.getAndSet(null);
                    if (sample != null) listener.cursor(sample);
                });
            }
            return;
        }
        // Capture the surface identity on the render callback, before this
        // event can queue behind a Surface replacement on the RTC executor.
        final long renderGeneration = type == 5 ? surfaceGeneration : 0;
        final Listener inviteTarget = type == 12 || type == 14 ? listener : null;
        execute(() -> {
            String value = new String(bytes, StandardCharsets.UTF_8);
            try {
                if (type == 3) {
                    if (!remote.isEmpty()) return;
                    if (value.contains("@")) {
                        identity = value;
                        secrets.put(scope, identity);
                    } else if (!identity.startsWith(value + "@")) identity = value;
                    publishSignaling(); return;
                }
                if (type == 6) { ui(() -> listener.clipboard(value)); return; }
                JSONObject event = new JSONObject(value);
                if (type == 12 || type == 14) {
                    long generation = event.getLong("generation");
                    JSONObject invite = event.getJSONObject(type == 12 ? "invite" : "activity");
                    String id = publicDeviceId;
                    final boolean policy = type == 14 && "account_control_policy_changed".equals(invite.opt("type"));
                    if (!identityOnline(id) || generation != signalGeneration ||
                            (!policy && !id.equals(invite.opt("to")))) return;
                    ui(() -> {
                        if (!identityOnline(id) || generation != signalGeneration || inviteTarget != listener) return;
                        if (type == 12) inviteTarget.displayInvite(invite);
                        else inviteTarget.controlActivity(invite);
                    });
                    return;
                }
                if (type == 13 && !remote.isEmpty() && !direct && !connected) {
                    ui(() -> listener.authenticating());
                    return;
                }
                if (type == 11) {
                    if (handle != 0) nRejectHost(handle, event.getString("id"), event.getLong("instance"));
                    return;
                }
                if (type == 1) {
                    int status = event.getInt("status");
                    if (!event.getBoolean("controller")) {
                        long generation=event.optLong("generation");
                        if(signalGeneration!=generation){signalGeneration=generation;presenceRequested=false;}
                        signalState = status;
                        signalReady = status == 1;
                        if (signalReady && remote.isEmpty()) main.removeCallbacks(timeout);
                        publishSignaling();
                    }
                    if (event.getBoolean("controller") && status == 1) {
                        ui(() -> listener.signaling(1, ""));
                    }
                    if (status == 6) fail(L10n.tr("服务器 TLS 证书校验失败"));
                    else if (status == 2) fail(L10n.tr("服务器登录失败，请检查服务器地址和网络"));
                    // A signaling retry is not a media disconnect. MiniRTC
                    // retains an established ICE session during this backoff
                    // and reports terminal peer/transport loss separately.
                    else if (status == 4 && connected) {
                        android.util.Log.i("FarlinkSignal", "signaling retry, keeping live media");
                    } else if (status == 5 || (status == 3 && connected))
                        fail(L10n.tr("信令连接中断，请重新连接"));
                    else if (!remote.isEmpty() && (status == 0 || status == 4)) ui(() -> listener.status(L10n.tr("正在连接信令服务器…")));
                } else if (type == 2) {
                    int status = event.getInt("status");
                    String reason = event.optString("reason", "");
                    if (connected && status >= 3)
                        android.util.Log.i("FarlinkSignal", "media status=" + status);
                    if (event.has("trust_reason")) {
                        String trustReason = event.optString("trust_reason", "rejected");
                        if (trustReason.equals("remote_assistance_disabled"))
                            fail(L10n.tr("对方未开启「允许他人远程协助」"));
                        else if (trustReason.equals("confirmation_denied"))
                            fail(L10n.tr("对方拒绝了远程连接请求"));
                        else if (trustReason.equals("confirmation_timeout"))
                            fail(L10n.tr("等待对方确认连接超时"));
                        else {
                            String detail = trustReason.equals("public_key_not_trusted")
                                    ? L10n.tr("对方未开启同账号免密或当前设备未受信任，请输入访问密码")
                                    : L10n.tr("设备信任验证失败，请输入访问密码");
                            ui(() -> { listener.passwordRejected(detail); close(); });
                        }
                        return;
                    }
                    if (status == 1) {
                        if (connected) return; // Repeated transport readiness is the same desktop session.
                        connected = true; main.removeCallbacks(timeout);
                        if (watchOnly) nWatchOnly(handle, true);
                        nReady(handle, appVersion, dataOnly ? null : accountTrustOnly ? new byte[0] :
                                resolutionStore.load(host, port, remote).toString().getBytes(StandardCharsets.UTF_8));
                        if (!dataOnly) {
                            audio = new AudioPlayer();
                            nControl(handle, 2, 1);
                        }
                        ui(() -> { listener.connected(); if(!closed){statisticsTick.run();fileTick.run();} });
                    } else if (status == 5 && connected && (!direct || "RemoteClosed".equals(reason))) {
                        ui(() -> { listener.hostDisconnected(); close(); });
                    } else if (status == 0 || status == 2) ui(() -> listener.connectionState(status));
                    else if (status == 6) ui(() -> { listener.passwordRejected(L10n.tr("远端密码错误")); close(); });
                    else {
                        String[] reasons = {"", "", "", L10n.tr("连接已断开"), L10n.tr("连接失败"), L10n.tr("远端已关闭连接"),
                                L10n.tr("远端密码错误"), L10n.tr("找不到该设备 ID"), L10n.tr("远端当前不可用")};
                        if (direct && status == 4) {
                            String diagnostic = L10n.tr("IP 直连失败，请检查电脑是否开启「允许他人远程协助」、直连地址及防火墙");
                            fail(diagnostic + (reason.isEmpty() ? "。" : "（" + reason + "）。"));
                        }
                        else fail(status >= 0 && status < reasons.length ? reasons[status] : L10n.tr("连接已结束"));
                    }
                } else if (type == 4) {
                    if ("desktop_wallpaper_preview".equals(event.optString("type"))) {
                        if (accountTrustOnly || !context.getSharedPreferences("settings", Context.MODE_PRIVATE)
                                .getBoolean("save_remote_previews", true)) return;
                        byte[] jpeg = wallpaperJpeg(event);
                        if (jpeg != null) ui(() -> listener.wallpaperPreview(jpeg));
                        return;
                    }
                    if(event.optInt("type",-1)==14){
                        networkStatistics.receiveRemoteEncoder(event.getJSONObject("video_codec").getString("encoder"));
                        return;
                    }
                    JSONObject info=event.optJSONObject("host_info");
                    if (info != null) {
                        supportsTextInput = info.optBoolean("supports_text_input", false);
                        // Host admission may finish after our own transport is ready.
                        if (watchOnly) nWatchOnly(handle, true);
                    }
                    ui(() -> {
                        if(event.optInt("type",-1)==10){
                            privacyScreen.receive(event,android.os.SystemClock.elapsedRealtime());
                            listener.privacyChanged();
                        } else if(event.optInt("type",-1)==5){
                            JSONObject service=event.optJSONObject("service_status");
                            privacyScreen.setInteractiveStage(service==null?"":service.optString("interactive_stage",""));
                            listener.privacyChanged();
                        }
                        listener.data(event);
                    });
                }
                else if (type == 5) {
                    int width = event.getInt("width"), height = event.getInt("height");
                    boolean hdr = event.optBoolean("hdr");
                    int display = event.optInt("frame_display", -1);
                    ui(() -> {
                        if (renderGeneration == surfaceGeneration) listener.videoSize(width, height, hdr, display);
                    });
                } else if (type == 7) {
                    RemoteNetworkStatistics.Report report = new RemoteNetworkStatistics.Report(event);
                    double now = RemoteNetworkStatistics.now();
                    networkStatistics.receive(report, now);
                    if (!connected && report.mode == 1) {
                        ui(() -> listener.statistics(networkStatistics.snapshot(now)));
                    }
                }
                else if (type == 9 && signalReady && presenceRequested) {
                    long generation=event.optLong("generation");
                    if(generation==signalGeneration)ui(()->{if(generation==signalGeneration)listener.presence(event);});
                } else if(type==10){
                    String name=event.getString("name"),path=event.optString("path");
                    double progress=event.getDouble("progress");boolean sending=event.getBoolean("sending");
                    long id = event.getLong("file_id");
                    ui(() -> {
                        if (id != (sending ? sendingFileId : receivingFileId)) return;
                        if (sending && (progress < 0 || progress >= 1)) sendingFileId = 0;
                        listener.fileTransfer(name, progress, sending, path.isEmpty() ? null : new File(path));
                    });
                }
            } catch (Exception error) {
                if (type == 3) fail(L10n.tr("设备身份保存失败，请检查安全存储"));
            }
        });
    }
    @SuppressWarnings("unused") private void onNativeAudio(byte[] pcm) {
        AudioPlayer player = audio;
        if (!closed && player != null) player.offer(pcm);
    }
    @SuppressWarnings("unused") private void onNativeVideoFrame(long id,double latency,int width,int height){
        if(!closed)networkStatistics.frame(id,latency,width,height,RemoteNetworkStatistics.now());
    }
    void videoSettings(RemoteVideoSettings.Values settings,long requestId){
        if(!settings.valid()||requestId<0||requestId>0xffffffffL)return;
        execute(()->{if(connected&&!nVideoSettings(handle,settings.quality,settings.frameRate,settings.preference,requestId))ui(()->listener.data(settings.status(requestId,false)));});
    }
    void displayResolution(RemoteDisplayResolutions.Request request){
        execute(()->{if(!connected||!nDisplayResolution(handle,request.displayId,request.displayKey,request.mode.width,request.mode.height,request.id))ui(()->listener.displayResolutionFailed(request.id));});
    }
    void rememberDisplayResolution(String displayKey,RemoteDisplayResolutions.Mode mode){
        if(!closed&&connected)resolutionStore.remember(host,port,remote,displayKey,mode);
    }
    boolean disconnectDeviceControls(JSONObject request) {
        String id = publicDeviceId;
        if (!identityOnline(id) || !id.equals(request.opt("from"))) return false;
        long generation = signalGeneration;
        byte[] bytes = request.toString().getBytes(StandardCharsets.UTF_8);
        if (bytes.length > 4096) return false;
        execute(() -> {
            if (identityOnline(id) && generation == signalGeneration && handle != 0)
                nControlDisconnect(handle, id, bytes);
        });
        return true;
    }
    void presenceRequest(JSONArray ids){
        // Own the caller's list before crossing to the serialized RTC executor.
        String devices=ids.toString();
        execute(()->{
            if(!signalReady||identity.isEmpty())return;
            try{
                JSONObject request=new JSONObject().put("type","recent_connections_presence")
                    .put("user_id",identity.split("@",2)[0]).put("devices",new JSONArray(devices)).put("subscribe",true);
                if(nPresenceRequest(handle,request.toString().getBytes(StandardCharsets.UTF_8)))presenceRequested=true;
            }catch(org.json.JSONException ignored){ }
        });
    }
    private static byte[] wallpaperJpeg(JSONObject event) {
        if (!"image/jpeg".equals(event.optString("mime"))) return null;
        int width = event.optInt("width"), height = event.optInt("height");
        String encoded = event.optString("data_b64");
        final int maxJpegBytes = 2 * 1024 * 1024;
        if (width < 1 || width > 4096 || height < 1 || height > 4096 ||
                encoded.isEmpty() || encoded.length() > 4 * ((maxJpegBytes + 2) / 3)) return null;
        byte[] jpeg;
        try { jpeg = Base64.decode(encoded, Base64.NO_WRAP); }
        catch (IllegalArgumentException malformed) { return null; }
        if (jpeg.length < 4 || jpeg.length > maxJpegBytes ||
                jpeg[jpeg.length - 2] != (byte)0xff || jpeg[jpeg.length - 1] != (byte)0xd9) return null;
        BitmapFactory.Options bounds = new BitmapFactory.Options();
        bounds.inJustDecodeBounds = true;
        BitmapFactory.decodeByteArray(jpeg, 0, jpeg.length, bounds);
        if (!"image/jpeg".equals(bounds.outMimeType) || width != bounds.outWidth || height != bounds.outHeight)
            return null;
        Bitmap decoded = BitmapFactory.decodeByteArray(jpeg, 0, jpeg.length);
        if (decoded == null) return null;
        decoded.recycle();
        return jpeg;
    }

    // Both MediaCodec and the software renderer submit to this Surface. Read
    // back only a card-sized copy, never the Flutter window or its controls.
    boolean copyVideoPreview(int width, int height, Consumer<Bitmap> completed) {
        if (accountTrustOnly || width <= 0 || height <= 0 || closed || !connected) return false;
        synchronized (surfaceLock) {
            if (surface == null || !surface.isValid()) return false;
            double scale = Math.min(1.0, Math.min(1280.0 / width, 720.0 / height));
            Bitmap bitmap = Bitmap.createBitmap(Math.max(1, (int)Math.round(width * scale)),
                    Math.max(1, (int)Math.round(height * scale)), Bitmap.Config.ARGB_8888);
            try {
                PixelCopy.request(surface, bitmap, status -> {
                    if (status == PixelCopy.SUCCESS) completed.accept(bitmap);
                    else {
                        bitmap.recycle();
                        completed.accept(null);
                    }
                }, main);
                return true;
            } catch (IllegalArgumentException invalidSurface) {
                bitmap.recycle();
                return false;
            }
        }
    }

    void surface(Surface value) {
        if (value == null) { detachSurfaceSync(); return; }
        final long generation;
        synchronized (surfaceLock) {
            if (closed) return;
            surface = value;
            generation = ++surfaceGeneration;
        }
        execute(() -> {
            synchronized (surfaceLock) {
                if (generation == surfaceGeneration && !closed && activeHandle != 0)
                    nSurface(activeHandle, value);
            }
        });
    }
    void detachSurfaceSync() {
        synchronized (surfaceLock) {
            surface = null;
            ++surfaceGeneration;
            if (activeHandle != 0) nDetachSurface(activeHandle);
        }
    }
    void pointer(float x, float y, int flag, int wheel) { execute(() -> { if (connected) nPointer(handle, x, y, flag, wheel); }); }
    void gamepad(long ticket, int slot, boolean attached, int buttons, int lt, int rt,
                 int lx, int ly, int rx, int ry) {
        execute(() -> {
            if (connected && !dataOnly && (!watchOnly || !attached))
                nGamepad(handle, ticket, slot, attached, buttons, lt, rt, lx, ly, rx, ry);
        });
    }
    void key(int code, boolean down) { execute(() -> { if (connected) nKey(handle, code, down); }); }
    void chord(int code,int[] modifiers) {
        if(closed||!connected)return;
        int[] keys=RemoteShortcuts.normalize(modifiers);
        execute(()->{
            if(!connected)return;
            try{for(int modifier:keys)nKey(handle,modifier,true);nKey(handle,code,true);}
            finally{nKey(handle,code,false);for(int i=keys.length-1;i>=0;i--)nKey(handle,keys[i],false);}
        });
    }
    boolean textEdit(int deletions,String text) {
        byte[] bytes=text.getBytes(StandardCharsets.UTF_8);
        boolean unicode=supportsTextInput;
        if(closed||!connected||deletions<0||deletions>4096||bytes.length>16*1024||text.indexOf('\0')>=0)return false;
        if(!unicode)for(char ch:text.toCharArray())if(KeyMap.ascii(ch)==0)return false;
        // Validate the entire edit before deleting anything. One RTC task preserves order.
        execute(()->{
            if(!connected)return;
            for(int i=0;i<deletions;i++){nKey(handle,8,true);nKey(handle,8,false);}
            if(unicode){if(bytes.length>0)nText(handle,bytes);}
            else for(char ch:text.toCharArray()){
                int code=KeyMap.ascii(ch);boolean shift=(code&0x100)!=0;
                if(shift)nKey(handle,16,true);nKey(handle,code&255,true);nKey(handle,code&255,false);if(shift)nKey(handle,16,false);
            }
        });
        return true;
    }
    void setWatchOnly(boolean enabled) {
        watchOnly = enabled;
        if (connected) execute(() -> nWatchOnly(handle, enabled));
    }
    void control(int type, int value) {
        AudioPlayer player = audio;
        if (type == 2 && player != null) player.setEnabled(value != 0);
        execute(() -> { if (connected){nControl(handle, type, value);if(type==4)networkStatistics.resetVideo();} });
    }
    void lockPrivacy() { sendPrivacy(true); }
    void togglePrivacy() { sendPrivacy(false); }
    private void sendPrivacy(boolean lock) {
        if(closed||!connected)return;
        boolean enable=!privacyScreen.active();
        long request=privacyScreen.begin(android.os.SystemClock.elapsedRealtime(),lock);
        if(request<0)return;
        listener.privacyChanged();
        execute(()->{if(connected&&!nPrivacy(handle,lock?3:enable?1:2,true))ui(()->{
            privacyScreen.failed(request);listener.privacyChanged();
        });});
    }
    void sendClipboard(byte[] bytes) {
        execute(() -> {
            boolean sent = connected && nClipboard(handle, bytes);
            ui(() -> listener.controlFeedback(sent ? L10n.tr("已发送，请在远端粘贴") : L10n.tr("指令发送失败，请重试")));
        });
    }
    void secureAttention(){execute(()->{
        boolean sent=connected&&nSecureAttention(handle);
        ui(()->listener.controlFeedback(sent?L10n.tr("已发送 Ctrl+Alt+Del"):L10n.tr("指令发送失败，请重试")));
    });}
    boolean sendControlJson(String json) {
        if (closed || !connected || json == null || json.isEmpty()) return false;
        execute(() -> { if (connected) nSendControlJson(handle, json.getBytes(StandardCharsets.UTF_8)); });
        return true;
    }
    void expectFile(long id) {
        receivingFileId = id;
        execute(() -> { if (connected) nExpectFile(handle, id); });
    }
    void cancelFiles() {
        // The viewer can outlive the file page, including a slow document provider.
        sendingFileId = receivingFileId = 0;
        execute(() -> nCancelFiles(handle));
    }
    void sendFile(android.net.Uri uri, long id) {
        sendingFileId = id;
        listener.fileTransfer(L10n.tr("正在读取所选文件…"), 0, true, null);
        documents.prepare(uri, new SessionDocuments.Prepared() {
            public void ready(File file, String name) {
                execute(() -> {
                    if (sendingFileId == id && connected && !watchOnly &&
                            nSendFile(handle, file.getAbsolutePath(), name.getBytes(StandardCharsets.UTF_8), id)) return;
                    file.delete();
                    reportFailure(name);
                });
            }
            public void failed() { reportFailure(L10n.tr("所选文件（无法读取或空间不足）")); }
            private void reportFailure(String name) {
                ui(() -> {
                    if (sendingFileId != id) return;
                    sendingFileId = 0;
                    listener.fileTransfer(name, -1, true, null);
                });
            }
        });
    }
    void saveFile(File file,android.net.Uri destination, Consumer<Boolean> completion){
        if(closed)return;
        documents.save(file,destination,success->ui(()->completion.accept(success)));
    }
    @Override public void close() {
        if (closed) return;
        closed = true; main.removeCallbacks(timeout);main.removeCallbacks(statisticsTick);main.removeCallbacks(fileTick);
        detachSurfaceSync();
        RTC.execute(() -> {
            main.removeCallbacks(timeout);
            if (audio != null) { audio.close(); audio = null; }
            password = "";
            synchronized (surfaceLock) {
                if (activeHandle != 0) { nDestroy(activeHandle); activeHandle = 0; }
                handle = 0;
                surface = null;
            }
            documents.close();
        });
    }
    private static native long nCreate(NativeSession owner, String host, int port, String identity, String logs, String roots, String trustKey, boolean controllerOnly, byte[] label);
    private static native String nInspectServerCertificate(String host, int port, String customCaPath);
    private static native String nGenerateTrustKey();
    private static native String nTrustInfo(String seed, String deviceId, byte[] label);
    private static native byte[] nSignAccountBind(String seed, byte[] username, byte[] deviceId, long timestamp);
    static native String directEndpoint(String input);
    private static native int nResumeSignal(long handle);
    private static native boolean nConnect(long handle, String identity, String remote, String password, String connectionMode, boolean accountTrustOnly, int ipFamily);
    private static native void nReady(long handle,String appVersion,byte[] displayResolutions);
    private static native void nPointer(long handle, float x, float y, int flag, int wheel);
    private static native void nGamepad(long handle, long ticket, int slot, boolean attached,
            int buttons, int lt, int rt, int lx, int ly, int rx, int ry);
    private static native void nKey(long handle, int code, boolean down);
    private static native void nText(long handle,byte[] text);
    private static native void nControl(long handle, int type, int value);
    private static native void nWatchOnly(long handle, boolean enabled);
    private static native boolean nDisplayResolution(long handle,int displayId,String displayKey,int width,int height,long requestId);
    private static native boolean nVideoSettings(long handle,int quality,int frameRate,int preference,long requestId);
    private static native boolean nControlDisconnect(long handle, String local, byte[] request);
    private static native boolean nPresenceRequest(long handle,byte[] data);
    private static native boolean nClipboard(long handle, byte[] data);
    private static native boolean nSecureAttention(long handle);
    private static native boolean nPrivacy(long handle,int flag,boolean blockLocalInput);
    private static native boolean nSendControlJson(long handle, byte[] payload);
    private static native void nExpectFile(long handle, long id);
    private static native void nCancelFiles(long handle);
    private static native void nFileDirectory(long handle,String directory);
    private static native boolean nSendFile(long handle,String path,byte[] name,long id);
    private static native boolean nPumpFiles(long handle);
    private static native void nSurface(long handle, Surface surface);
    private static native void nDetachSurface(long handle);
    private static native void nSetDefaultIceNetwork(long handle, String[] addresses);
    private static native void nSetLocalInterfaces(String[] addresses);
    private static native void nRejectHost(long handle, String id, long instance);
    private static native void nDestroy(long handle);
}
