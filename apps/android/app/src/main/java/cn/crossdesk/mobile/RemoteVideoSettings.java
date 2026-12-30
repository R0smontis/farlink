package cn.crossdesk.mobile;

import android.content.SharedPreferences;
import org.json.JSONObject;

/** Same request/acknowledgement and rollback rules as the iOS controller. */
final class RemoteVideoSettings {
    static final String PRESET_KEY = "video_quality_preset";
    static final String FPS_KEY = "video_target_fps";
    static int savedPreset(SharedPreferences settings) {
        int preset = settings.getInt(PRESET_KEY, 2);
        return preset >= 0 && preset <= 4 ? preset : 2;
    }
    static int savedFps(SharedPreferences settings) {
        int fps = settings.getInt(FPS_KEY, 60);
        return fps >= 15 && fps <= 240 ? fps : 60;
    }
    static boolean validFrameRate(int frameRate){return frameRate==30||frameRate==60||frameRate==90||frameRate==120||frameRate==144;}
    static int wireQualityForPreset(int preset){return preset<=2?2:preset==3?1:0;}
    static int wireFps(int requested) {
        int best = 30;
        for (int rate : new int[]{60, 90, 120, 144}) {
            if (Math.abs(rate - requested) <= Math.abs(best - requested)) best = rate;
        }
        return best;
    }
    static int presetForWireQuality(int quality){return quality>=2?0:quality==1?3:4;}
    private static final int[] SHORT_EDGE = {0, 0, 1440, 1080, 720};
    private static final int[] CAP_MBPS = {60, 30, 14, 8, 1};

    static JSONObject subscription(int preset, int fps, long id, int width, int height,
                                   boolean audio, boolean watchOnly) throws org.json.JSONException {
        int edge = SHORT_EDGE[preset];
        if (width < 2 || height < 2) { width = 3840; height = 2160; }
        // A mirror may advertise its previous encoded size. Always send the
        // ceiling so a step up never becomes an accidental native request.
        double scale = Math.min((double) edge / Math.min(width, height),
                16384.0 / Math.max(width, height));
        return new JSONObject().put("type", "deskhub_preview").put("version", 2)
                .put("request_id", id).put("fps", 60).put("frame_rate", fps)
                .put("quality", wireQualityForPreset(preset)).put("preference", 1)
                .put("adaptive_resolution", false).put("watch_only", watchOnly).put("audio", audio)
                .put("width", 2 * Math.round(width * scale / 2))
                .put("height", 2 * Math.round(height * scale / 2))
                .put("max_bitrate_bps", CAP_MBPS[preset] * 1000000);
    }
    static String[] preferences(){return new String[]{L10n.tr("帧率优先"),L10n.tr("画质优先"),L10n.tr("平衡")};}
    static String[] details(){return new String[]{
        L10n.tr("优先保持画面流畅，带宽或编码压力较大时会更积极地降低分辨率。"),
        L10n.tr("始终保持较高分辨率，带宽不足时通过降低帧率来保证画面清晰度。"),
        L10n.tr("兼顾清晰度和流畅度，只在持续压力下逐步降低分辨率。")};}
    static final class Values {
        final int quality,frameRate,preference;
        Values(int quality,int frameRate,int preference){this.quality=quality;this.frameRate=frameRate;this.preference=preference;}
        boolean valid(){return quality>=0&&quality<=2&&validFrameRate(frameRate)&&preference>=0&&preference<=2;}
        JSONObject status(long requestId,boolean accepted){
            try{return new JSONObject().put("type",12).put("video_settings",new JSONObject().put("quality",quality).put("frame_rate",frameRate).put("preference",preference).put("request_id",requestId).put("accepted",accepted));}
            catch(org.json.JSONException impossible){throw new IllegalStateException(impossible);}
        }
    }
    boolean supported,supportsHighFps,pending,failed,observed;
    Values selection,applied;
    long requestId,appliedRequestId;

    // Several Flutter presets share a wire quality. Keep the exact choice
    // and desired cadence independent of the host's acknowledged values.
    private final SharedPreferences settings;
    int requestedPreset, requestedFps;
    private int pendingPreset = -1, pendingFps;
    // Only the Flutter client persists caps, keyed by device and route.
    private int customBps, pendingBps, customWidth, customHeight, pendingWidth, pendingHeight;
    private boolean editing() { return pending && pendingPreset >= 0; }
    int selectedWidth() { return editing() ? pendingWidth : customWidth; }
    int selectedHeight() { return editing() ? pendingHeight : customHeight; }
    int selectedCustomBps() { return pending && pendingPreset >= 0 ? pendingBps : customBps; }
    JSONObject subscriptionForSelection(int fps, long id, int width, int height,
            boolean audio, boolean watchOnly) throws org.json.JSONException {
        JSONObject request = subscription(selectedPreset(), fps, id, width, height, audio, watchOnly);
        int cap = selectedCustomBps();
        int desired = editing() ? pendingFps : requestedFps;
        if (supportsHighFps && desired != fps && !validFrameRate(desired))
            request.put("custom_fps", desired);
        if (cap > 0) {
            int w = selectedWidth(), h = selectedHeight();
            boolean rotate = width > 0 && height > 0 && (width > height) != (w > h);
            request.put("max_bitrate_bps", cap).put("quality", 2)
                    .put("width", rotate ? h : w).put("height", rotate ? w : h);
        }
        return request;
    }
    int selectedPreset() { return pending && pendingPreset >= 0 ? pendingPreset : requestedPreset; }

    RemoteVideoSettings(SharedPreferences settings) { this(1, 1920, settings); }
    Values requestedTarget() {
        return new Values(wireQualityForPreset(requestedPreset), Math.min(wireFps(requestedFps), maxFps()), 1);
    }
    int reportedPreset() {
        return !observed || customBps > 0 || applied.quality == wireQualityForPreset(requestedPreset)
                ? requestedPreset : presetForWireQuality(applied.quality);
    }
    long beginSelection(Integer preset, Integer fps) {
        return beginSelection(preset, fps, preset == null ? selectedCustomBps() : 0);
    }
    long beginSelection(Integer preset, Integer fps, int bitrateBps) {
        return beginSelection(preset, fps, bitrateBps, bitrateBps == 0 ? 0 : selectedWidth(),
                bitrateBps == 0 ? 0 : selectedHeight());
    }
    long beginSelection(Integer preset, Integer fps, int bitrateBps, int width, int height) {
        if (bitrateBps != 0 && (bitrateBps < 1000000 || bitrateBps > 500000000)) return -1;
        if ((width != 0 || height != 0) && (bitrateBps == 0 || width < 2 || height < 2 ||
                width > 16384 || height > 16384 || ((width | height) & 1) != 0)) return -1;
        // A second tap may update the other field before the first reply arrives.
        boolean editing = pending && pendingPreset >= 0;
        int nextPreset = preset != null ? preset : editing ? pendingPreset : requestedPreset;
        int nextFps = fps != null ? fps : editing ? pendingFps : requestedFps;
        if (nextPreset < 0 || nextPreset > 4 || nextFps < 15 || nextFps > 240) return -1;
        long id = begin(new Values(wireQualityForPreset(nextPreset), Math.min(wireFps(nextFps), maxFps()), 1));
        if (id >= 0) {
            pendingPreset = nextPreset;
            pendingFps = nextFps;
            pendingBps = bitrateBps;
            pendingWidth = width;
            pendingHeight = height;
        }
        return id;
    }
    RemoteVideoSettings(int preference){this(preference,1920);}
    RemoteVideoSettings(int preference,int displayLongEdge){this(preference,displayLongEdge,null);}
    private RemoteVideoSettings(int preference, int displayLongEdge, SharedPreferences settings) {
        this.settings = settings;
        // Start within common mobile decoder limits. Hardware availability and
        // maximum resolution vary, and AV1 may still need software fallback.
        // Small screens need no more than 720p; larger screens start at 1080p.
        // Report the conservative applied cadence until the host confirms the
        // desired cadence after advertising video-settings support.
        int quality=displayLongEdge>0&&displayLongEdge<=1280?0:1;
        int validPreference=preference>=0&&preference<=2?preference:1;
        applied=new Values(quality,30,validPreference);
        requestedPreset = settings == null ? presetForWireQuality(quality) : savedPreset(settings);
        requestedFps = settings == null ? 60 : savedFps(settings);
        selection = new Values(wireQualityForPreset(requestedPreset), wireFps(requestedFps), validPreference);
    }
    void setSupported(boolean value){setSupported(value,false);}
    void setSupported(boolean value,boolean highFps){
        supported=value;supportsHighFps=value&&highFps;
        if(!value){selection=applied;pending=false;failed=false;pendingPreset=-1;}
        else if(!supportsHighFps&&selection.frameRate>60){
            selection=new Values(selection.quality,60,selection.preference);
            if(pending){pending=false;failed=false;selection=applied;pendingPreset=-1;}
        }
    }
    int maxFps(){return supportsHighFps?144:60;}
    boolean supportsFrameRate(int frameRate){return supported&&validFrameRate(frameRate)&&(frameRate<=60||supportsHighFps);}
    void observe(Values value){
        if(!value.valid()||(value.frameRate>60&&!supportsHighFps))return;
        applied=value;
        observed=true;
        if(!pending)selection=value;
    }
    long begin(Values value){
        if(!supportsFrameRate(value.frameRate)||!value.valid())return -1;
        pendingPreset=-1;
        requestId=(requestId+1)&0xffffffffL;selection=value;pending=true;failed=false;return requestId;
    }
    void receive(Values value,long responseId,boolean accepted){
        if(!supportsFrameRate(value.frameRate)||!value.valid()||responseId<0||responseId>0xffffffffL||(int)(requestId-responseId)<0)return;
        if(accepted&&(int)(responseId-appliedRequestId)>=0){applied=value;appliedRequestId=responseId;observed=true;}
        if(responseId!=requestId)return;
        if (accepted && pending && pendingPreset >= 0) {
            customBps = pendingBps;
            customWidth = pendingWidth;
            customHeight = pendingHeight;
            requestedPreset = pendingPreset;
            requestedFps = pendingFps;
            if (settings != null) settings.edit().putInt(PRESET_KEY, requestedPreset).putInt(FPS_KEY, requestedFps).apply();
        }
        pendingPreset=-1;
        pending=false;failed=!accepted;selection=applied;
    }
    void receive(JSONObject message){
        try{
            if(message.getInt("type")!=12)return;
            JSONObject settings=message.getJSONObject("video_settings");
            for(String key:new String[]{"quality","frame_rate","preference","request_id"}){
                Object value=settings.get(key);if(!(value instanceof Integer)&&!(value instanceof Long))return;
            }
            long quality=settings.getLong("quality"),rate=settings.getLong("frame_rate"),preference=settings.getLong("preference");
            if(quality<0||quality>2||!(rate==30||rate==60||rate==90||rate==120||rate==144)||preference<0||preference>2)return;
            Object accepted=settings.opt("accepted");if(accepted!=null&&!(accepted instanceof Boolean))return;
            receive(new Values((int)quality,(int)rate,(int)preference),settings.getLong("request_id"),Boolean.TRUE.equals(accepted));
        }catch(org.json.JSONException ignored){ }
    }
    void expire(long expiredId){if(pending&&expiredId==requestId){selection=applied;pending=false;failed=true;}}
    String feedback(){return !supported?L10n.tr("连接建立后可调整，需被控端支持。"):failed?L10n.tr("调整失败，请重试。"):"";}
}
