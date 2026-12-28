package cn.crossdesk.mobile;

import static cn.crossdesk.mobile.FarlinkMobilePlugin.mapOf;

import android.content.ActivityNotFoundException;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Build;
import android.os.Handler;
import android.os.SystemClock;
import android.provider.Settings;
import androidx.core.content.FileProvider;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InterruptedIOException;
import java.net.HttpURLConnection;
import java.net.SocketTimeoutException;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.function.Consumer;
import org.json.JSONException;

/** Downloads run independently of the credential/connection queue. Only the main thread launches activities. */
final class MobileUpdater {
    private static final String PENDING_NAME = "pending_android_update";
    private static final String PENDING_HASH = "pending_android_update_sha256";
    private static final int BUFFER_SIZE = 64 * 1024;
    private final Context context;
    private final Handler main;
    private final Consumer<Map<String, Object>> progress;
    private final SharedPreferences settings;
    private final File directory;
    private final ExecutorService worker = Executors.newSingleThreadExecutor(r -> new Thread(r, "Farlink update"));
    private Download active;
    private Map<String, Object> selection;
    private boolean checking;
    private boolean closed;

    MobileUpdater(Context context, Handler main, Consumer<Map<String, Object>> progress) {
        this.context = context;
        this.main = main;
        this.progress = progress;
        settings = context.getSharedPreferences("settings", Context.MODE_PRIVATE);
        directory = new File(context.getCacheDir(), "updates");
    }

    void check(String channel, Consumer<Map<String, Object>> result) {
        if (active != null || checking) {
            result.accept(AndroidRelease.failed("Update already in progress"));
            return;
        }
        checking = true;
        selection = null;
        worker.execute(() -> {
            Map<String, Object> response;
            try {
                response = AndroidRelease.check(BuildConfig.RELEASE_VERSION, channel, new Request()::metadata);
            } catch (IOException | JSONException | SecurityException error) {
                response = AndroidRelease.failed(error.getMessage());
            }
            Map<String, Object> completed = response;
            main.post(() -> {
                if (closed) return;
                checking = false;
                selection = completed;
                result.accept(completed);
            });
        });
    }

    boolean download(String url, String checksums, String name, String expected) {
        if (active != null) return false;
        if (!AndroidRelease.matchesSelection(selection, name) || !url.equals(selection.get("downloadUrl")) ||
                !checksums.equals(selection.get("checksumUrl")) ||
                !AndroidRelease.validDownload(url, checksums, name, expected)) {
            emit("failed", 0, 0, "Invalid Farlink release URL, filename or checksum");
            return false;
        }
        // The Install button can be tapped again after returning from Android settings.
        if (name.equals(settings.getString(PENDING_NAME, "")) && new File(directory, name).isFile() &&
                (expected.isEmpty() || expected.equalsIgnoreCase(settings.getString(PENDING_HASH, "")))) {
            return installPending();
        }
        active = new Download(name);
        Download download = active;
        worker.execute(() -> download.run(url, checksums, expected));
        return true;
    }

    boolean installPending() {
        if (active != null) return false;
        String name = settings.getString(PENDING_NAME, "");
        String hash = settings.getString(PENDING_HASH, "");
        if (!AndroidRelease.matchesSelection(selection, name) || !AndroidRelease.SHA256.matcher(hash).matches() ||
                !new File(directory, name).isFile()) {
            clearPending();
            emit("failed", 0, 0, "No verified APK is available");
            return false;
        }
        active = new Download(name);
        Download download = active;
        worker.execute(() -> download.run(null, null, hash));
        return true;
    }

    private void clearPending() {
        settings.edit().remove(PENDING_NAME).remove(PENDING_HASH).apply();
    }

    // Android versionName is only X.Y.Z. Check the full CI tag inside the
    // verified APK, including on retries after granting install permission.
    private boolean matchesArchive(File apk) {
        PackageInfo info = context.getPackageManager().getPackageArchiveInfo(
                apk.getAbsolutePath(), PackageManager.GET_META_DATA);
        return info != null && context.getPackageName().equals(info.packageName) &&
                info.applicationInfo != null && info.applicationInfo.metaData != null &&
                AndroidRelease.matchesArchive(apk.getName(), info.versionName,
                        info.applicationInfo.metaData.getString("cn.farlink.releaseVersion"));
    }

    boolean cancel() {
        if (active == null || active.cancelled) return false;
        active.cancelled = true;
        HttpURLConnection connection = active.connection;
        // A blocked socket read must also be cancellable. disconnect() can block on Android.
        if (connection != null) new Thread(connection::disconnect, "Farlink cancel update").start();
        return true;
    }

    void close() {
        closed = true;
        cancel();
        worker.shutdownNow();
    }

    private void install(File apk, long size) {
        try {
            if (Build.VERSION.SDK_INT >= 26 && !context.getPackageManager().canRequestPackageInstalls()) {
                Intent permission = new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                        Uri.parse("package:" + context.getPackageName()));
                context.startActivity(permission.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
                emit("needs_permission", size, size, "");
                return;
            }
            Uri uri = FileProvider.getUriForFile(context, context.getPackageName() + ".fileprovider", apk);
            Intent intent = new Intent(Intent.ACTION_VIEW)
                    .setDataAndType(uri, "application/vnd.android.package-archive")
                    .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_ACTIVITY_NEW_TASK);
            context.startActivity(intent);
            emit("installing", size, size, "");
        } catch (ActivityNotFoundException | SecurityException | IllegalArgumentException error) {
            emit("failed", size, size, error.getMessage() == null ? "Cannot open Android installer" : error.getMessage());
        }
    }

    private void emit(String status, long downloaded, long total, String error) {
        progress.accept(mapOf("type", "mobileUpdateProgress", "status", status,
                "downloadedBytes", downloaded, "totalBytes", total, "error", error));
    }

    private final class Download extends Request {
        final File apk;
        long downloaded, total = -1;

        Download(String name) { apk = new File(directory, name); }

        void report(String status) {
            long done = downloaded, length = total;
            main.post(() -> { if (!closed && !cancelled) emit(status, done, length, ""); });
        }

        void run(String url, String checksums, String expected) {
            boolean cached = url == null;
            File part = new File(directory, apk.getName() + ".part");
            String failure = null;
            try {
                checkCancelled();
                MessageDigest digest = MessageDigest.getInstance("SHA-256");
                if (cached) {
                    downloaded = total = apk.length();
                    report("verifying");
                    try (InputStream input = new FileInputStream(apk)) {
                        read(input, null, digest);
                    }
                } else {
                    if (!directory.isDirectory() && !directory.mkdirs()) throw new IOException("Cannot create update cache");
                    report("downloading");
                    try {
                        HttpURLConnection response = open(url);
                        total = response.getContentLengthLong();
                        try (InputStream input = response.getInputStream(); FileOutputStream output = new FileOutputStream(part)) {
                            read(input, output, digest);
                        }
                    } finally {
                        disconnect();
                    }
                    if (downloaded == 0 || total >= 0 && downloaded != total) throw new IOException("Incomplete APK download");
                    total = downloaded;
                    report("verifying");
                    String published = AndroidRelease.checksum(text(checksums, 1024 * 1024), apk.getName());
                    if (!expected.isEmpty() && !expected.equalsIgnoreCase(published))
                        throw new IOException("APK checksum does not match release");
                    expected = published;
                }
                checkCancelled();
                if (!expected.equalsIgnoreCase(hex(digest.digest()))) {
                    if (cached) {
                        clearPending();
                        apk.delete();
                    }
                    throw new IOException("APK SHA-256 checksum does not match");
                }
                if (!cached && !part.renameTo(apk)) throw new IOException("Cannot save verified APK");
                if (!matchesArchive(apk)) {
                    if (cached) clearPending();
                    apk.delete();
                    throw new IOException("APK package or release version does not match the selected update");
                }
                if (!cached) {
                    String previous = settings.getString(PENDING_NAME, "");
                    settings.edit().putString(PENDING_NAME, apk.getName()).putString(PENDING_HASH, expected).apply();
                    if (!previous.equals(apk.getName()) && AndroidRelease.validName(previous)) new File(directory, previous).delete();
                }
            } catch (IOException | NoSuchAlgorithmException | SecurityException error) {
                failure = error.getMessage() == null ? "Update download failed" : error.getMessage();
            } finally {
                if (!cached) part.delete();
            }
            String error = failure;
            main.post(() -> {
                active = null;
                if (closed) return;
                if (cancelled) emit("cancelled", downloaded, total, "");
                else if (error != null) emit("failed", downloaded, total, error);
                else install(apk, downloaded);
            });
        }

        private void read(InputStream input, FileOutputStream output, MessageDigest digest) throws IOException {
            byte[] buffer = new byte[BUFFER_SIZE];
            long last = 0;
            int count;
            while ((count = input.read(buffer)) != -1) {
                checkCancelled();
                digest.update(buffer, 0, count);
                if (output == null) continue;
                output.write(buffer, 0, count);
                downloaded += count;
                long now = SystemClock.elapsedRealtime();
                if (now - last >= 100 || downloaded == total) {
                    report("downloading");
                    last = now;
                }
            }
        }
    }

    private static String hex(byte[] digest) {
        StringBuilder value = new StringBuilder(64);
        for (byte b : digest) value.append(Character.forDigit((b & 255) >>> 4, 16)).append(Character.forDigit(b & 15, 16));
        return value.toString();
    }

    private static class Request {
        volatile boolean cancelled;
        volatile HttpURLConnection connection;
        private long deadline;

        String metadata(String address, int limit) throws IOException {
            // Share a budget across the release list and asset pages. Reserve a short, separate API attempt.
            if (AndroidRelease.API.equals(address)) deadline = SystemClock.elapsedRealtime() + 4000;
            else if (deadline == 0) deadline = SystemClock.elapsedRealtime() + 8000;
            return text(address, limit);
        }

        private int timeout(int maximum) throws SocketTimeoutException {
            if (deadline == 0) return maximum; // APK and checksum downloads keep their own socket timeouts.
            long remaining = deadline - SystemClock.elapsedRealtime();
            if (remaining <= 0) throw new SocketTimeoutException("Update check timed out");
            return (int) Math.min(remaining, Math.min(maximum, 4000));
        }

        void checkCancelled() throws InterruptedIOException {
            if (cancelled || Thread.currentThread().isInterrupted()) throw new InterruptedIOException("Update cancelled");
        }

        void disconnect() {
            HttpURLConnection current = connection;
            connection = null;
            if (current != null) current.disconnect();
        }

        HttpURLConnection open(String address) throws IOException {
            URL url = new URL(address);
            for (int redirects = 0; redirects <= 5; redirects++) {
                checkCancelled();
                HttpURLConnection current = (HttpURLConnection) url.openConnection();
                connection = current;
                current.setConnectTimeout(timeout(10000));
                current.setReadTimeout(timeout(20000));
                current.setInstanceFollowRedirects(false);
                current.setRequestProperty("User-Agent", "Farlink-Android-Updater");
                current.setRequestProperty("Accept-Encoding", "identity");
                if (address.equals(AndroidRelease.API)) current.setRequestProperty("Accept", "application/vnd.github+json");
                else if (deadline != 0) current.setRequestProperty("Accept", "text/html");
                checkCancelled();
                int status = current.getResponseCode();
                if (status == HttpURLConnection.HTTP_OK) return current;
                String location = current.getHeaderField("Location");
                if (deadline != 0 || status < 300 || status >= 400 || location == null)
                    throw new IOException("GitHub request failed (HTTP " + status + ")");
                disconnect();
                url = new URL(url, location);
                String host = url.getHost();
                if (!url.getProtocol().equals("https") || url.getUserInfo() != null || url.getPort() != -1 && url.getPort() != 443 ||
                        !(host.equals("github.com") || host.equals("release-assets.githubusercontent.com") ||
                                host.equals("github-releases.githubusercontent.com") || host.equals("objects.githubusercontent.com")))
                    throw new IOException("Untrusted GitHub redirect");
            }
            throw new IOException("Too many GitHub redirects");
        }

        String text(String address, int limit) throws IOException {
            try {
                HttpURLConnection response = open(address);
                if (response.getContentLengthLong() > limit) throw new IOException("GitHub response is too large");
                try (InputStream input = response.getInputStream()) {
                    ByteArrayOutputStream output = new ByteArrayOutputStream();
                    byte[] buffer = new byte[8192];
                    int count;
                    while ((count = input.read(buffer)) != -1) {
                        checkCancelled();
                        if (deadline != 0) timeout(4000);
                        if (output.size() + count > limit) throw new IOException("GitHub response is too large");
                        output.write(buffer, 0, count);
                    }
                    return output.toString(StandardCharsets.UTF_8.name());
                }
            } finally {
                disconnect();
            }
        }
    }
}
