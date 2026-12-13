package cn.crossdesk.mobile;

import org.json.JSONObject;

/** Same request/acknowledgement and rollback rules as the iOS controller. */
final class RemoteVideoSettings {
    static boolean validFrameRate(int frameRate){return frameRate==30||frameRate==60||frameRate==90||frameRate==120||frameRate==144;}
    static int wireQualityForPreset(int preset){return preset<=2?2:preset==3?1:0;}
    static int presetForWireQuality(int quality){return quality>=2?0:quality==1?3:4;}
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
    boolean supported,supportsHighFps,pending,failed;
    Values selection,applied;
    long requestId,appliedRequestId;
    RemoteVideoSettings(int preference){this(preference,1920);}
    RemoteVideoSettings(int preference,int displayLongEdge){
        // Start within common mobile decoder limits. Hardware availability and
        // maximum resolution vary, and AV1 may still need software fallback.
        // Small screens need no more than 720p; larger screens start at 1080p.
        // Report the conservative applied cadence until the host confirms the
        // desired 60 fps default after advertising video-settings support.
        int quality=displayLongEdge>0&&displayLongEdge<=1280?0:1;
        int validPreference=preference>=0&&preference<=2?preference:1;
        applied=new Values(quality,30,validPreference);
        selection=new Values(quality,60,validPreference);
    }
    void setSupported(boolean value){setSupported(value,false);}
    void setSupported(boolean value,boolean highFps){
        supported=value;supportsHighFps=value&&highFps;
        if(!value){selection=applied;pending=false;failed=false;}
        else if(!supportsHighFps&&selection.frameRate>60){
            selection=new Values(selection.quality,60,selection.preference);
            if(pending){pending=false;failed=false;selection=applied;}
        }
    }
    int maxFps(){return supportsHighFps?144:60;}
    boolean supportsFrameRate(int frameRate){return supported&&validFrameRate(frameRate)&&(frameRate<=60||supportsHighFps);}
    void observe(Values value){
        if(!value.valid()||(value.frameRate>60&&!supportsHighFps))return;
        applied=value;
        if(!pending)selection=value;
    }
    long begin(Values value){
        if(!supportsFrameRate(value.frameRate)||!value.valid())return -1;
        requestId=(requestId+1)&0xffffffffL;selection=value;pending=true;failed=false;return requestId;
    }
    void receive(Values value,long responseId,boolean accepted){
        if(!supportsFrameRate(value.frameRate)||!value.valid()||responseId<0||responseId>0xffffffffL||(int)(requestId-responseId)<0)return;
        if(accepted&&(int)(responseId-appliedRequestId)>=0){applied=value;appliedRequestId=responseId;}
        if(responseId!=requestId)return;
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
