package cn.crossdesk.mobile;

import java.io.IOException;
import java.net.SocketTimeoutException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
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

    private static String section(String tag, String badge) {
        return "<section id='release-" + tag + "'><a href='/R0smontis/farlink/releases/tag/" + tag +
                "'>Farlink</a><span>" + badge + "</span><div class='markdown-body'>" +
                "<span>Draft</span><a href='" + ROOT + "tag/v9.0.0'>notes</a></div></section>";
    }

    private static String assets(String version) {
        String directory = "/R0smontis/farlink/releases/download/v" + version + "/";
        return "<a class='file' href=\"" + directory + "farlink-android-arm64-" + version + ".apk\">APK</a>"
                + "<a href='https://github.com" + directory + "SHA256SUMS'>sums</a>";
    }

    @Test public void comparesPreRunAndAttemptNumericallyAcrossBothSources() throws Exception {
        JSONArray previews = new JSONArray().put(release("1.8.1-pre.10.1")).put(release("1.8.1-pre.9.99"))
                .put(release("1.8.1-pre.10.2"));
        for (String current : new String[]{"v1.8.1-pre.9.99+local", "1.8.1-pre.10.1"}) {
            assertEquals("v1.8.1-pre.10.2", AndroidRelease.select(previews, current, "").get("tag"));
            assertEquals("current", AndroidRelease.select(previews, current, "stable").get("status"));
        }
        assertEquals("current", AndroidRelease.select(previews, "1.8.1-pre.10.2+42", "beta").get("status"));
        assertEquals("current", AndroidRelease.select(previews, "1.8.1", "beta").get("status"));

        List<String> requests = new ArrayList<>();
        String version = "1.8.0-beta.8.pre.10.1";
        Map<String, Object> result = AndroidRelease.check("1.8.0-beta.8.pre.9.9", "", (url, limit) -> {
            requests.add(url);
            if (url.equals(AndroidRelease.WEB)) return section("v1.8.0-beta.8.pre.9.9", "Pre-release")
                    + "<a rel='next' href='/R0smontis/farlink/releases?page=2'>Next</a>";
            if (url.equals(AndroidRelease.WEB + "?page=2")) return section("v" + version, "Pre-release");
            assertEquals(ROOT + "expanded_assets/v" + version, url);
            return assets(version);
        });
        assertEquals(version, result.get("version"));
        assertEquals(Arrays.asList(AndroidRelease.WEB, AndroidRelease.WEB + "?page=2",
                ROOT + "expanded_assets/v" + version), requests);
    }

    private static String datedSection(String version, String time) {
        return section("v" + version, version.contains("-") ? "Pre-release" : "Latest")
                .replace("<div class=", "<relative-time prefix='' datetime='" + time + "'></relative-time><div class=");
    }

    @Test public void postFinalRunsAreOrderedByReleaseTimeOnlyAcrossTheFinal() throws Exception {
        String early = "1.8.1-pre.34.1", stable = "1.8.1", previous = "1.8.1-pre.72.1", latest = "1.8.1-pre.74.1";
        String t34 = "2026-12-16T14:41:43Z", tFinal = "2026-12-18T02:16:55Z";
        String t72 = "2026-12-27T18:22:22Z", t74 = "2026-12-27T19:56:53Z";
        JSONArray history = new JSONArray().put(release(stable).put("published_at", tFinal))
                .put(release(latest).put("published_at", t74)).put(release(early).put("published_at", t34))
                .put(release(previous).put("published_at", t72));
        Map<String, Object> update = AndroidRelease.select(history, "v" + previous + "+local", "");
        assertEquals(latest, update.get("version"));
        assertEquals("current", AndroidRelease.select(history, latest, "").get("status"));
        assertEquals("current", AndroidRelease.select(history, previous, "stable").get("status"));
        assertEquals("current", AndroidRelease.select(history, stable, "").get("status"));
        assertEquals(latest, AndroidRelease.select(history, stable, "beta").get("version"));
        assertEquals(latest, AndroidRelease.select(history, "1.8.0", "beta").get("version"));
        assertEquals(stable, AndroidRelease.select(history, early, "stable").get("version"));
        assertEquals(latest, AndroidRelease.select(history, early, "beta").get("version"));
        JSONArray nextBase = new JSONArray(history.toString()).put(release("1.8.2-pre.75.1"));
        assertEquals("1.8.2-pre.75.1", AndroidRelease.select(nextBase, latest, "").get("version"));
        assertEquals("current", AndroidRelease.select(nextBase, stable, "").get("status"));
        assertTrue(AndroidRelease.matchesSelection(update, "farlink-android-arm64-" + latest + ".apk"));
        String name = "farlink-android-arm64-" + latest + ".apk";
        assertTrue(AndroidRelease.matchesArchive(name, stable, latest));
        assertFalse(AndroidRelease.matchesArchive(name, stable, previous));
        assertFalse(AndroidRelease.matchesArchive(name, stable, stable));
        assertFalse(AndroidRelease.matchesArchive(name, stable, null));
        assertFalse(AndroidRelease.matchesArchive(name, "1.8.0", latest));
        assertFalse(AndroidRelease.matchesSelection(update, "farlink-android-arm64-" + stable + ".apk"));
        assertFalse(AndroidRelease.matchesSelection(null, APK));
        assertFalse(AndroidRelease.matchesSelection(AndroidRelease.select(history, latest, ""),
                "farlink-android-arm64-" + latest + ".apk"));

        AndroidRelease.Fetcher web = (url, limit) -> {
            if (url.equals(AndroidRelease.WEB)) return datedSection(stable, tFinal) + datedSection(latest, t74)
                    + "<a rel='next' href='/R0smontis/farlink/releases?page=2'>Next</a>";
            if (url.equals(AndroidRelease.WEB + "?page=2")) return datedSection(early, t34) + datedSection(previous, t72);
            assertEquals(ROOT + "expanded_assets/v" + latest, url);
            return assets(latest);
        };
        assertEquals(latest, AndroidRelease.check(previous, "", web).get("version"));
        assertEquals("current", AndroidRelease.check(latest, "", web).get("status"));
        assertEquals("current", AndroidRelease.check(previous, "stable", web).get("status"));
        assertEquals(latest, AndroidRelease.check(previous, "", (url, limit) -> {
            if (url.equals(AndroidRelease.WEB)) return section("v" + stable, "Latest")
                    .replace("<span>Draft</span>", "<relative-time datetime='2027-01-01T00:00:00Z'></relative-time>")
                    + datedSection(previous, t72);
            assertEquals(AndroidRelease.API, url);
            return history.toString();
        }).get("version"));
        history.getJSONObject(1).put("assets", new JSONArray());
        assertEquals("current", AndroidRelease.select(history, previous, "").get("status"));
        for (String date : new String[]{"", "2026-02-30T00:00:00Z", t72}) {
            history.getJSONObject(0).put("published_at", date);
            assertEquals("current", AndroidRelease.select(history, previous, "").get("status"));
        }
        history.getJSONObject(0).put("published_at", "2027-01-01T00:00:00Z");
        assertEquals(stable, AndroidRelease.select(history, latest, "").get("version"));
        assertEquals("current", AndroidRelease.select(history, "1.8.1-pre.73.1", "").get("status"));
        assertEquals("current", AndroidRelease.select(new JSONArray().put(release(previous)
                .put("published_at", "2027-01-02T00:00:00Z")), latest, "").get("status"));
    }

    @Test public void webHonorsChannelAndSkipsDraftsNotesAndMissingAndroidPackages() throws Exception {
        String page = section("v1.2.3", "Latest") + section("v1.2.4", "") + section("v2.0.0", "Pre-release")
                + section("v3.0.0-pre.2", "") + section("v4.0.0", "Draft")
                + "<!--" + section("v5.0.0", "") + "--><script>" + section("v6.0.0", "") + "</script>"
                + "<a rel='next' href='https://example.org/R0smontis/farlink/releases?page=2'>Next</a>";
        List<String> requests = new ArrayList<>();
        Map<String, Object> stable = AndroidRelease.check("1.2.2-pre.8", "stable", (url, limit) -> {
            requests.add(url);
            if (url.equals(AndroidRelease.WEB)) return page;
            if (url.equals(ROOT + "expanded_assets/v1.2.4")) return assets("1.2.4").replace("arm64", "x86");
            assertEquals(ROOT + "expanded_assets/v1.2.3", url);
            return assets("1.2.3");
        });
        assertEquals(Arrays.asList(AndroidRelease.WEB, ROOT + "expanded_assets/v1.2.4",
                ROOT + "expanded_assets/v1.2.3"), requests);
        assertEquals(ROOT + "tag/v1.2.3", stable.get("releaseUrl"));
        assertEquals(DOWNLOAD + APK, stable.get("downloadUrl"));
        assertEquals(DOWNLOAD + "SHA256SUMS", stable.get("checksumUrl"));

        assertEquals("current", AndroidRelease.check("1.2.4", "stable", (url, limit) -> {
            assertEquals(AndroidRelease.WEB, url);
            return page;
        }).get("status"));
        assertEquals("v3.0.0-pre.2", AndroidRelease.check("1.2.4", "beta", (url, limit) -> {
            if (url.equals(AndroidRelease.WEB)) return page;
            assertEquals(ROOT + "expanded_assets/v3.0.0-pre.2", url);
            return assets("3.0.0-pre.2");
        }).get("tag"));
    }

    @Test public void untrustedOrIncompleteWebAssetsFallBackToValidatedApi() throws Exception {
        String good = assets("1.2.3");
        String api = new JSONArray().put(release("1.2.3")).put(release("2.0.0-pre.2")).toString();
        for (String bad : new String[]{
                "<!--" + good + "--><script>" + good + "</script><![CDATA[" + good + "]]>",
                good.replace("href=", "data-href="), good.replace(".apk", ".apk?fake"),
                good.replace("https://github.com", "https://example.org"),
                good.replace("v1.2.3/SHA256SUMS", "v1.2.4/SHA256SUMS"),
                good.replace("SHA256SUMS", "SHA256SUMS.macos.txt")}) {
            List<String> requests = new ArrayList<>();
            Map<String, Object> result = AndroidRelease.check("1.2.2-pre.9", "stable", (url, limit) -> {
                requests.add(url);
                if (url.equals(AndroidRelease.WEB)) return section("v1.2.3", "");
                if (url.equals(AndroidRelease.API)) return api;
                return bad;
            });
            assertEquals(Arrays.asList(AndroidRelease.WEB, ROOT + "expanded_assets/v1.2.3", AndroidRelease.API), requests);
            assertEquals(1234L, result.get("sizeBytes"));
            assertEquals(DOWNLOAD + APK, result.get("downloadUrl"));
        }
    }

    @Test public void invalidPageAndTimeoutUseApiButInvalidChannelsNeverOfferUpdates() throws Exception {
        String api = new JSONArray().put(release("1.2.3")).toString();
        for (String page : new String[]{"<html>Sign in</html>", section("v1.2.3", "")
                .replace("href='/R0smontis", "href='https://example.org/R0smontis"), null}) {
            assertEquals("v1.2.3", AndroidRelease.check("1.2.2", "", (url, limit) -> {
                if (url.equals(AndroidRelease.API)) return api;
                assertEquals(AndroidRelease.WEB, url);
                if (page == null) throw new SocketTimeoutException();
                return page;
            }).get("tag"));
        }
        assertEquals("failed", AndroidRelease.select(new JSONArray(api), "1.2.2", "unknown").get("status"));
    }

    @Test public void incompletePaginationAndAssetTimeoutDoNotReportCurrent() throws Exception {
        String api = new JSONArray().put(release("1.2.3")).toString();
        String next = "<a rel='next' href='" + AndroidRelease.WEB + "?page=2'>Next</a>";
        Map<String, Object> result = AndroidRelease.check("1.2.2", "", (url, limit) -> {
            if (url.equals(AndroidRelease.WEB)) return section("v1.2.2", "") + next;
            if (url.equals(AndroidRelease.WEB + "?page=2")) return "<html>Sign in</html>";
            assertEquals(AndroidRelease.API, url);
            return api;
        });
        assertEquals("v1.2.3", result.get("tag"));
        List<String> requests = new ArrayList<>();
        assertThrows(SocketTimeoutException.class, () -> AndroidRelease.check("1.2.2", "", (url, limit) -> {
            requests.add(url);
            if (url.equals(AndroidRelease.WEB)) return section("v1.2.3", "");
            throw new SocketTimeoutException();
        }));
        assertEquals(Arrays.asList(AndroidRelease.WEB, ROOT + "expanded_assets/v1.2.3", AndroidRelease.API), requests);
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
