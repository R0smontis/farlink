package cn.crossdesk.mobile;

import java.io.IOException;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/** Adapts GitHub's public release sections and expanded assets to the API selector. */
final class GitHubReleasePage {
    private static final String ORIGIN = "https://github.com";
    private static final String TAG = AndroidRelease.RELEASES + "tag/";
    private static final Pattern HIDDEN = Pattern.compile("(?is)<!--.*?(?:-->|\\z)|<!\\[CDATA\\[.*?(?:]]>|\\z)"
            + "|<(script|style)\\b[^>]*>.*?(?:</\\1>|\\z)");
    private static final Pattern SECTION = Pattern.compile("(?i)<section\\s+([^<>]+)>");
    private static final Pattern LINK = Pattern.compile("(?i)<a\\s+([^<>]+)>");
    private static final Pattern TIME = Pattern.compile("(?i)<relative-time\\s+([^<>]+)>");
    private static final Pattern ATTRIBUTE = Pattern.compile(
            "\\G\\s*([\\w:.-]++)(?:\\s*=\\s*(?:\"([^\"]*)\"|'([^']*)'|[^\\s>]+))?(?=\\s|/?$)");
    private static final Pattern DRAFT = Pattern.compile("(?i)>\\s*Draft\\s*</span>");
    private static final Pattern PRE_RELEASE = Pattern.compile("(?i)>\\s*Pre-release\\s*</span>");

    private GitHubReleasePage() {}

    // Consume whole attributes. Only a quoted href is a link, never data-href or text in a title.
    private static String attribute(Matcher element, String name) {
        Matcher attributes = ATTRIBUTE.matcher(element.group(1));
        while (attributes.find()) {
            if (!name.equalsIgnoreCase(attributes.group(1))) continue;
            if (attributes.group(2) != null) return attributes.group(2);
            if (attributes.group(3) != null) return attributes.group(3);
            break;
        }
        return "";
    }

    private static String path(Matcher link) {
        String href = attribute(link, "href");
        if (href.startsWith(ORIGIN + "/")) href = href.substring(ORIGIN.length());
        return href.replace("%2B", "+").replace("%2b", "+");
    }

    static JSONArray releases(AndroidRelease.Fetcher fetch) throws IOException, JSONException {
        JSONArray releases = new JSONArray();
        String page = HIDDEN.matcher(fetch.text(AndroidRelease.WEB, 2 * 1024 * 1024)).replaceAll("");
        readSections(page, releases);
        // Match the API's 20-release window. Never follow an arbitrary pagination URL.
        Matcher links = LINK.matcher(page);
        while (links.find()) {
            if ("next".equals(attribute(links, "rel")) &&
                    (AndroidRelease.LIST + "?page=2").equals(path(links))) {
                String next = fetch.text(AndroidRelease.WEB + "?page=2", 2 * 1024 * 1024);
                readSections(HIDDEN.matcher(next).replaceAll(""), releases);
                break;
            }
        }
        return releases;
    }

    private static void readSections(String page, JSONArray releases) throws IOException, JSONException {
        Matcher sections = SECTION.matcher(page);
        int before = releases.length();
        while (sections.find()) {
            String anchor = attribute(sections, "data-release-anchor");
            if (anchor.isEmpty()) anchor = attribute(sections, "id");
            if (!anchor.startsWith("release-")) continue;
            String tag = anchor.substring("release-".length());
            int end = page.indexOf("</section>", sections.end());
            if (end < 0) throw new IOException("Incomplete GitHub release section");
            String header = page.substring(sections.end(), end);
            // Release notes may mention unrelated tags and badges.
            int body = header.indexOf("markdown-body");
            if (body >= 0) header = header.substring(0, body);
            if (DRAFT.matcher(header).find()) continue;
            Matcher time = TIME.matcher(header);
            String published = time.find() ? attribute(time, "datetime") : "";
            Matcher links = LINK.matcher(header);
            while (links.find()) {
                if (!(TAG + tag).equals(path(links))) continue;
                releases.put(new JSONObject().put("tag_name", tag)
                        .put("published_at", published)
                        .put("html_url", ORIGIN + TAG + tag).put("draft", false)
                        .put("prerelease", PRE_RELEASE.matcher(header).find()));
                break;
            }
        }
        if (releases.length() == before) throw new IOException("No GitHub release sections found");
    }

    static JSONArray assets(String html, String tag) throws JSONException {
        String directory = AndroidRelease.RELEASES + "download/" + tag + "/";
        JSONArray assets = new JSONArray();
        Matcher links = LINK.matcher(HIDDEN.matcher(html).replaceAll(""));
        while (links.find()) {
            String path = path(links);
            if (!path.startsWith(directory)) continue;
            assets.put(new JSONObject().put("name", path.substring(directory.length()))
                    .put("browser_download_url", ORIGIN + path));
        }
        return assets;
    }
}
