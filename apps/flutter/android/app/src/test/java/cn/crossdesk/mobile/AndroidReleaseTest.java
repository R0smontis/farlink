package cn.crossdesk.mobile;

import java.io.IOException;
import java.util.Map;
import org.json.JSONArray;
import org.json.JSONObject;
import org.junit.Test;
import static org.junit.Assert.*;

public class AndroidReleaseTest {
    private static final String ROOT = "https://github.com/R0smontis/farlink/releases/";
    private static final String DOWNLOAD = ROOT + "download/v1.2.3/";
    private static final String APK = "farlink-android-arm64-1.2.3.apk";
    private static final String SUM = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

    private static JSONObject release(String version) throws Exception {
        String tag = "v" + version;
        String directory = ROOT + "download/" + tag + "/";
        String apk = "farlink-android-arm64-" + version + ".apk";
        return new JSONObject().put("tag_name", tag).put("draft", false).put("prerelease", version.contains("-"))
                .put("html_url", ROOT + "tag/" + tag).put("body", "Release " + tag)
                .put("assets", new JSONArray()
                        .put(new JSONObject().put("name", apk).put("browser_download_url", directory + apk).put("size", 1234L))
                        .put(new JSONObject().put("name", "SHA256SUMS").put("browser_download_url", directory + "SHA256SUMS")));
    }

    @Test public void channelAndSemanticVersionDetermineHighestInstallableRelease() throws Exception {
        JSONArray releases = new JSONArray().put(release("1.10.0-beta.10")).put(release("1.11.0").put("draft", true))
                .put(release("1.10.0-beta.2")).put(release("1.2.3")).put(release("1.2.4").put("assets", new JSONArray()));
        Map<String, Object> stable = AndroidRelease.select(releases, "1.2.2", "stable");
        assertEquals("available", stable.get("status"));
        assertEquals("v1.2.3", stable.get("tag"));
        assertEquals(DOWNLOAD + APK, stable.get("downloadUrl"));
        assertEquals(DOWNLOAD + "SHA256SUMS", stable.get("checksumUrl"));
        assertEquals(1234L, stable.get("sizeBytes"));
        assertEquals("current", AndroidRelease.select(releases, "v1.2.3+45", "stable").get("status"));
        assertEquals("1.10.0-beta.10", AndroidRelease.select(releases, "1.10.0-beta.3", "beta").get("version"));
        releases.put(release("1.10.0"));
        assertEquals("1.10.0", AndroidRelease.select(releases, "1.10.0-beta.10", "beta").get("version"));
    }

    @Test public void checksumMustReferToExactApkAndSameRelease() throws Exception {
        String sums = SUM + "  " + APK + ".extra\n" + SUM.toUpperCase(java.util.Locale.ROOT) + " *./" + APK + "\r\n";
        assertEquals(SUM.toUpperCase(java.util.Locale.ROOT), AndroidRelease.checksum(sums, APK));
        assertThrows(IOException.class, () -> AndroidRelease.checksum(SUM + "  " + APK + ".extra\n", APK));
        assertFalse(AndroidRelease.validDownload(DOWNLOAD + APK, DOWNLOAD + "SHA256SUMS", "../" + APK, ""));
        assertFalse(AndroidRelease.validDownload(DOWNLOAD + APK, ROOT + "download/v1.2.4/SHA256SUMS", APK, ""));
        assertFalse(AndroidRelease.validDownload(DOWNLOAD + APK, "", APK, ""));
        assertTrue(AndroidRelease.validDownload(DOWNLOAD + APK, "", APK, SUM));
        JSONObject mismatched = release("1.2.3");
        mismatched.getJSONArray("assets").getJSONObject(1).put("browser_download_url", ROOT + "download/v1.2.4/SHA256SUMS");
        assertEquals("failed", AndroidRelease.select(new JSONArray().put(mismatched), "1.2.2", "stable").get("status"));
    }
}
