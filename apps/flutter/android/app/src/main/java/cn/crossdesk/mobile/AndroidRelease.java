package cn.crossdesk.mobile;

import static cn.crossdesk.mobile.FarlinkMobilePlugin.mapOf;

import java.io.IOException;
import java.net.URI;
import java.time.LocalDateTime;
import java.time.format.DateTimeParseException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/** Selects matching APK and checksum assets from the same Farlink release. */
final class AndroidRelease {
    static final String API = "https://api.github.com/repos/R0smontis/farlink/releases?per_page=20";
    static final String LIST = "/R0smontis/farlink/releases";
    static final String WEB = "https://github.com" + LIST;
    static final String RELEASES = LIST + "/";
    private static final String DOWNLOADS = RELEASES + "download/";
    private static final String PREFIX = "farlink-android-arm64-";
    private static final String SUMS = "SHA256SUMS";
    private static final Pattern VERSION = Pattern.compile("v?((0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)"
            + "(?:-([0-9A-Za-z-]+(?:\\.[0-9A-Za-z-]+)*))?(?:\\+[0-9A-Za-z-]+(?:\\.[0-9A-Za-z-]+)*)?)");
    private static final Pattern NUMERIC = Pattern.compile("[0-9]+");
    static final Pattern SHA256 = Pattern.compile("[a-fA-F0-9]{64}");
    private static final Pattern CHECKSUM_LINE = Pattern.compile("(?m)^([a-fA-F0-9]{64})[ \\t]+\\*?(?:\\./)?([^\\r\\n]+)$");

    interface Fetcher {
        String text(String address, int limit) throws IOException;
    }

    private final JSONObject release;
    private final Version version;
    private final String published;

    private AndroidRelease(JSONObject release, Version version) {
        this.release = release;
        this.version = version;
        this.published = publicationTime(release.optString("published_at"));
    }

    // Only GitHub's publication time can establish the order of a final
    // release and CI runs on the same base. Editing notes must not affect it.
    private static String publicationTime(String value) {
        if (value.length() != 20 || value.charAt(10) != 'T' || !value.endsWith("Z") || value.startsWith("0000")) return "";
        try {
            LocalDateTime.parse(value.substring(0, 19));
            return value;
        } catch (DateTimeParseException invalid) {
            return "";
        }
    }

    private boolean newerThan(Version installed, String installedDate) {
        if (!version.requiresPublicationOrder(installed)) return version.compareTo(installed) > 0;
        return !installedDate.isEmpty() && published.compareTo(installedDate) > 0;
    }

    private static final class Version implements Comparable<Version> {
        final String name;
        final String[] core, pre;

        Version(Matcher match) {
            name = match.group(1);
            core = new String[]{match.group(2), match.group(3), match.group(4)};
            pre = match.group(5) == null ? new String[0] : match.group(5).split("\\.");
        }

        static Version parse(String tag) {
            if (tag.length() > 255) return null;
            Matcher match = VERSION.matcher(tag);
            if (!match.matches()) return null;
            Version version = new Version(match);
            for (String part : version.pre) {
                if (part.length() > 1 && part.charAt(0) == '0' && NUMERIC.matcher(part).matches()) return null;
            }
            return version;
        }

        // SemVer numeric identifiers have no size limit and cannot have leading zeros.
        private static int compareNumber(String a, String b) {
            return a.length() == b.length() ? a.compareTo(b) : Integer.compare(a.length(), b.length());
        }

        private boolean workflowBuild() {
            int last = pre.length - 1;
            if (last < 1 || !NUMERIC.matcher(pre[last]).matches()) return false;
            return pre[last - 1].equals("pre") || (last >= 2 && pre[last - 2].equals("pre")
                    && NUMERIC.matcher(pre[last - 1]).matches());
        }

        boolean requiresPublicationOrder(Version other) {
            return Arrays.equals(core, other.core) && ((pre.length == 0 && other.workflowBuild())
                    || (other.pre.length == 0 && workflowBuild()));
        }

        @Override public int compareTo(Version other) {
            for (int i = 0; i < core.length; i++) {
                int order = compareNumber(core[i], other.core[i]);
                if (order != 0) return order;
            }
            if (pre.length == 0 || other.pre.length == 0) return Integer.compare(other.pre.length, pre.length);
            for (int i = 0; i < Math.min(pre.length, other.pre.length); i++) {
                String a = pre[i], b = other.pre[i];
                if (a.equals(b)) continue;
                boolean numeric = NUMERIC.matcher(a).matches();
                if (numeric != NUMERIC.matcher(b).matches()) return numeric ? -1 : 1;
                return numeric ? compareNumber(a, b) : a.compareTo(b);
            }
            return Integer.compare(pre.length, other.pre.length);
        }
    }

    static Map<String, Object> check(String current, String channel, Fetcher fetch) throws IOException, JSONException {
        try {
            JSONArray releases = GitHubReleasePage.releases(fetch);
            Map<String, Object> result = select(releases, current, channel, fetch);
            if (result != null) return result;
        } catch (IOException | JSONException error) {
            if (Thread.currentThread().isInterrupted()) throw error;
            // A failed web request must not prevent the independent API fallback.
        }
        return select(new JSONArray(fetch.text(API, 5 * 1024 * 1024)), current, channel);
    }

    static Map<String, Object> select(JSONArray releases, String current, String channel) throws IOException, JSONException {
        return select(releases, current, channel, null);
    }

    private static Map<String, Object> select(JSONArray releases, String current, String channel, Fetcher web)
            throws IOException, JSONException {
        Version installed = Version.parse(current);
        if (installed == null) return failed("Invalid current version");
        if (channel.isEmpty()) channel = installed.pre.length > 0 ? "beta" : "stable";
        if (!channel.equals("stable") && !channel.equals("beta")) return failed("Invalid update channel");
        boolean stable = channel.equals("stable");
        List<AndroidRelease> history = new ArrayList<>();
        String installedDate = "";
        for (int i = 0; i < releases.length(); i++) {
            JSONObject release = releases.optJSONObject(i);
            if (release == null || !Boolean.FALSE.equals(release.opt("draft")) ||
                    !(release.opt("prerelease") instanceof Boolean)) continue;
            String tag = release.optString("tag_name", "");
            Version version = Version.parse(tag);
            if (version == null) continue;
            if (!(RELEASES + "tag/" + tag).equals(releasePath(release.optString("html_url")))) continue;
            if (!validName(PREFIX + version.name + ".apk")) continue;
            AndroidRelease item = new AndroidRelease(release, version);
            history.add(item);
            if (installedDate.isEmpty() && version.compareTo(installed) == 0) installedDate = item.published;
        }
        List<AndroidRelease> candidates = new ArrayList<>();
        boolean missingDates = false;
        for (AndroidRelease item : history) {
            if (stable && (item.version.pre.length > 0 || item.release.optBoolean("prerelease"))) continue;
            if (item.version.requiresPublicationOrder(installed) &&
                    (installedDate.isEmpty() || item.published.isEmpty())) missingDates = true;
            if (item.newerThan(installed, installedDate)) candidates.add(item);
        }
        // Mirror libs/update/include/release_order.h. Sorting by date would
        // let a rerun of an older build displace a higher run number.
        candidates.sort((a, b) -> b.version.compareTo(a.version));
        for (int first = 0; first < candidates.size();) {
            AndroidRelease top = candidates.get(first);
            int end = first + 1;
            while (end < candidates.size() && Arrays.equals(top.version.core, candidates.get(end).version.core)) end++;
            if (top.version.pre.length == 0) {
                int preview = first + 1;
                while (preview < end && candidates.get(preview).version.pre.length == 0) preview++;
                int cut = preview;
                while (cut < end && candidates.get(cut).newerThan(top.version, top.published)) cut++;
                Collections.rotate(candidates.subList(first, cut), first - preview);
            }
            first = end;
        }
        boolean missingChecksums = false;
        int remainingPages = 3;
        for (AndroidRelease candidate : candidates) {
            JSONObject release = candidate.release;
            Version version = candidate.version;
            String tag = release.optString("tag_name");
            if (web != null && remainingPages-- == 0) break;
            JSONArray assets = web == null ? release.optJSONArray("assets") :
                    GitHubReleasePage.assets(web.text(WEB + "/expanded_assets/" + tag, 1024 * 1024), tag);
            if (assets == null) continue;
            String apk = PREFIX + version.name + ".apk";
            String download = "", checksums = "";
            long size = 0;
            for (int j = 0; j < assets.length(); j++) {
                JSONObject asset = assets.optJSONObject(j);
                if (asset == null) continue;
                String name = asset.optString("name");
                if (!apk.equals(name) && !SUMS.equals(name)) continue;
                String url = asset.optString("browser_download_url");
                if (!(DOWNLOADS + tag + "/" + name).equals(releasePath(url))) continue;
                if (apk.equals(name)) {
                    download = url;
                    size = Math.max(0L, asset.optLong("size"));
                } else checksums = url;
            }
            if (download.isEmpty()) continue;
            if (checksums.isEmpty()) {
                missingChecksums = true;
                continue;
            }
            return mapOf("status", "available", "tag", tag, "version", version.name, "releaseUrl", release.optString("html_url"),
                    "downloadUrl", download, "checksumUrl", checksums, "sizeBytes", size,
                    "notes", release.isNull("body") ? "" : release.optString("body"), "error", "");
        }
        // An unreadable page or unconfirmed assets need API confirmation, a filtered list does not.
        if (web != null && (history.isEmpty() || missingDates || !candidates.isEmpty())) return null;
        if (missingChecksums) return failed("Release is missing SHA256SUMS");
        return result("current", installed.name, "");
    }

    static Map<String, Object> failed(String error) {
        return result("failed", "", error == null ? "Update check failed" : error);
    }

    private static Map<String, Object> result(String status, String version, String error) {
        return mapOf("status", status, "tag", "", "version", version, "releaseUrl", "", "downloadUrl", "",
                "checksumUrl", "", "sizeBytes", 0L, "notes", "", "error", error);
    }

    private static String releasePath(String url) {
        try {
            URI uri = URI.create(url);
            if ("https".equalsIgnoreCase(uri.getScheme()) && "github.com".equalsIgnoreCase(uri.getRawAuthority()) &&
                    uri.getRawQuery() == null && uri.getRawFragment() == null) return uri.getPath();
        } catch (IllegalArgumentException invalid) {
            // A malformed asset URL cannot identify a release.
        }
        return "";
    }

    static boolean validName(String name) {
        if (!name.startsWith(PREFIX) || !name.endsWith(".apk") || name.length() > 250) return false;
        String suffix = name.substring(PREFIX.length(), name.length() - 4);
        return !suffix.startsWith("v") && Version.parse(suffix) != null;
    }

    // A cached APK is only reusable after a fresh selection in this process.
    static boolean matchesSelection(Map<String, Object> selection, String name) {
        return selection != null && "available".equals(selection.get("status")) &&
                validName(name) && name.equals(PREFIX + selection.get("version") + ".apk");
    }

    static boolean matchesArchive(String name, String versionName, String releaseVersion) {
        if (!validName(name) || releaseVersion == null || !name.equals(PREFIX + releaseVersion + ".apk")) return false;
        Version version = Version.parse(releaseVersion);
        return version != null && String.join(".", version.core).equals(versionName);
    }

    static boolean validDownload(String download, String checksums, String name, String digest) {
        if (!validName(name)) return false;
        String path = releasePath(download);
        String version = name.substring(PREFIX.length(), name.length() - 4);
        String directory = DOWNLOADS + "v" + version + "/";
        if (!path.equals(directory + name)) directory = DOWNLOADS + version + "/";
        if (!path.equals(directory + name)) return false;
        return digest.isEmpty() ? (directory + SUMS).equals(releasePath(checksums)) : SHA256.matcher(digest).matches();
    }

    static String checksum(String text, String name) throws IOException {
        Matcher lines = CHECKSUM_LINE.matcher(text);
        while (lines.find()) if (name.equals(lines.group(2))) return lines.group(1);
        throw new IOException("SHA256SUMS does not contain the selected APK");
    }
}
