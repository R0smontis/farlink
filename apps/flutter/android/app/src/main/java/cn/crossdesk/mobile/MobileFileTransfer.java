package cn.crossdesk.mobile;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.net.Uri;
import android.os.Handler;
import io.flutter.embedding.engine.plugins.activity.ActivityPluginBinding;
import io.flutter.plugin.common.PluginRegistry;
import java.io.File;
import java.util.Map;
import java.util.UUID;
import java.util.function.Consumer;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import static cn.crossdesk.mobile.FarlinkMobilePlugin.mapOf;

/** One user-initiated transfer at a time. Never expose the phone's filesystem to the peer. */
final class MobileFileTransfer implements PluginRegistry.ActivityResultListener {
    private static final int PICK = 0x46f1, SAVE = 0x46f2;
    private final Consumer<Map<String, Object>> emit;
    private final Handler main;
    private ActivityPluginBinding activity;
    private NativeSession session;
    private long binding, sequence, pending;
    private String operation = "", transfer = "", destination;
    private int picker;
    private Uri selected;
    private File received;
    private final Runnable timeout = () -> finish("对端未响应，请检查文件传输权限后重试");

    MobileFileTransfer(Handler main, Consumer<Map<String, Object>> emit) {
        this.main = main;
        this.emit = emit;
    }

    void attach(ActivityPluginBinding binding) {
        if (activity != null) activity.removeActivityResultListener(this);
        activity = binding;
        if (activity != null) activity.addActivityResultListener(this);
    }

    private void event(Map<String, Object> value) {
        value.put("binding", binding);
        emit.accept(value);
    }

    void close(NativeSession owner) {
        if (session == null || session != owner) return;
        main.removeCallbacks(timeout);
        session.cancelFiles();
        event(mapOf("closed", true));
        session = null;
        operation = transfer = "";
        pending = binding = 0;
        received = null;
        selected = null;
    }

    private void finish(String message) {
        main.removeCallbacks(timeout);
        if (operation.equals("copy")) {
            if (received == null) session.cancelFiles();
            else session.expectFile(0);
        }
        pending = 0;
        operation = transfer = "";
        selected = null;
        event(mapOf("message", message, "readyToSave", received != null));
    }

    private boolean send(JSONObject msg) throws JSONException {
        msg.put("type", "file_browser").put("version", 1);
        return session.sendControlJson(msg.toString());
    }

    private boolean request(String op, JSONObject msg) throws JSONException {
        pending = ++sequence;
        operation = op;
        main.postDelayed(timeout, 20000);
        if (!send(msg.put("id", pending).put("op", op))) {
            finish("发送文件请求失败");
            return false;
        }
        return true;
    }

    boolean command(NativeSession owner, long token, String action, Map<?, ?> args) {
        if (action.equals("filesOpen")) {
            if (session != null || picker != 0) return false;
            session = owner;
            binding = token;
            return true;
        }
        if (session != owner || token != binding) return false;
        if (action.equals("filesClose")) { close(owner); return true; }
        if (!operation.isEmpty() || picker != 0) return false;
        String path = args.get("path") instanceof String text ? text : "";
        try {
            switch (action) {
                case "filesList":
                    return request("list", new JSONObject().put("path", path).put("pagination", 1)
                            .put("cursor", args.get("cursor")));
                case "filesDownload":
                    if (path.isEmpty() || received != null) return false;
                    transfer = UUID.randomUUID().toString();
                    return request("copy", new JSONObject().put("paths", new JSONArray().put(path))
                            .put("transfer_id", transfer).put("destination", transfer));
                case "filesUpload":
                    if (path.isEmpty()) return false;
                    destination = path;
                    return pick(PICK, new Intent(Intent.ACTION_OPEN_DOCUMENT));
                case "filesSave":
                    return received != null && pick(SAVE, new Intent(Intent.ACTION_CREATE_DOCUMENT)
                            .putExtra(Intent.EXTRA_TITLE, received.getName()));
                default: return false;
            }
        } catch (JSONException error) { finish("无法创建文件请求"); return false; }
    }

    private boolean pick(int code, Intent intent) {
        if (activity == null) return false;
        try {
            activity.getActivity().startActivityForResult(
                    intent.addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), code);
            picker = code;
            return true;
        } catch (ActivityNotFoundException error) { return false; }
    }

    @Override public boolean onActivityResult(int code, int result, Intent data) {
        if (code != picker || picker == 0) return false;
        picker = 0;
        if (session == null) return true;
        Uri uri = data == null ? null : data.getData();
        if (result != Activity.RESULT_OK || uri == null || !"content".equals(uri.getScheme())) {
            finish("已取消选择");
        } else if (code == SAVE) {
            operation = "save";
            final long token = binding;
            session.saveFile(received, uri, ok -> {
                if (binding == token && operation.equals("save")) {
                    if (ok) { received.delete(); received = null; }
                    finish(ok ? "已保存到手机" : "保存失败，请重新选择保存位置");
                }
            });
        } else {
            selected = uri;
            try {
                JSONObject item = new JSONObject().put("file_id", sequence + 1).put("directory", "");
                request("prepare", new JSONObject().put("destination", destination)
                        .put("items", new JSONArray().put(item)));
            } catch (JSONException error) { finish("无法准备文件"); }
        }
        return true;
    }

    void data(NativeSession owner, JSONObject msg) {
        if (owner != session || session == null || msg.optInt("version") != 1 ||
                !"file_browser".equals(msg.optString("type"))) return;
        String op = msg.optString("op");
        long id = msg.optLong("id");
        boolean matchingDownload = !transfer.isEmpty() && transfer.equals(msg.optString("transfer_id"));
        try {
            if (op.equals("prepare") && matchingDownload && transfer.equals(msg.optString("destination"))) {
                JSONArray items = msg.optJSONArray("items");
                JSONObject item = items != null && items.length() == 1 ? items.optJSONObject(0) : null;
                long fileId = item == null ? 0 : item.optLong("file_id");
                boolean accept = fileId > 0 && fileId <= 0xffffffffL && item.optString("directory").isEmpty();
                if (accept) session.expectFile(fileId);
                if (!send(new JSONObject().put("op", "reply").put("id", id).put("ok", accept)) || !accept)
                    finish("对端无法提供所选文件");
                return;
            }
            if (op.equals("notice") && matchingDownload && !msg.optBoolean("ok")) {
                finish("对端无法读取文件");
                return;
            }
            if (!op.equals("reply") || pending == 0 || id != pending) return;
            pending = 0;
            if (!msg.optBoolean("ok")) {
                finish("host_file_transfer_disabled".equals(msg.optString("error"))
                        ? "被控端未允许文件传输" : "无法访问所选目录或文件");
            } else if (operation.equals("list")) {
                main.removeCallbacks(timeout);
                operation = "";
                event(mapOf("listing", msg.toString()));
            } else if (operation.equals("prepare")) {
                main.removeCallbacks(timeout);
                operation = "upload";
                session.sendFile(selected, id);
            }
        } catch (JSONException error) { finish("文件传输响应无效"); }
    }

    void progress(NativeSession owner, String name, double fraction, boolean sending, File file) {
        if (session == null || session != owner || !operation.equals(sending ? "upload" : "copy")) return;
        main.removeCallbacks(timeout);
        if (fraction < 0) { finish("传输失败：" + name); return; }
        if (fraction >= 1) {
            if (!sending) received = file;
            finish((sending ? "已发送：" : "已接收，请保存：") + name);
        } else {
            event(mapOf("progress", fraction, "name", name));
        }
    }
}
