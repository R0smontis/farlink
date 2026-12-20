package cn.crossdesk.mobile;

import android.app.Activity;
import android.content.Context;
import android.content.pm.ActivityInfo;
import android.media.MediaCodecInfo;
import android.media.MediaCodecList;
import android.media.MediaFormat;
import android.os.Build;
import android.view.Display;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.Window;
import io.flutter.plugin.platform.PlatformView;

// MediaCodec must present PQ buffers directly to SurfaceFlinger. A Flutter
// SurfaceProducer composites the decoded frame into the SDR application layer.
final class AndroidHdrView implements PlatformView, SurfaceHolder.Callback {
    interface Sink {
        void attachHdr(AndroidHdrView view, Surface surface);
        void detachHdr(AndroidHdrView view);
    }

    static String unavailable(Activity activity) {
        if (activity == null) return "hdr_output_unavailable";
        Display display = activity.getWindowManager().getDefaultDisplay();
        boolean panel = false;
        for (int type : display.getHdrCapabilities().getSupportedHdrTypes())
            if (type == Display.HdrCapabilities.HDR_TYPE_HDR10) panel = true;
        if (!panel) return "hdr_output_unavailable";
        for (MediaCodecInfo info : new MediaCodecList(MediaCodecList.REGULAR_CODECS).getCodecInfos()) {
            if (info.isEncoder() || (Build.VERSION.SDK_INT >= 29 && !info.isHardwareAccelerated())) continue;
            for (String mime : info.getSupportedTypes()) {
                if (!MediaFormat.MIMETYPE_VIDEO_HEVC.equalsIgnoreCase(mime)) continue;
                for (MediaCodecInfo.CodecProfileLevel level : info.getCapabilitiesForType(mime).profileLevels) {
                    if (level.profile == MediaCodecInfo.CodecProfileLevel.HEVCProfileMain10 ||
                        level.profile == MediaCodecInfo.CodecProfileLevel.HEVCProfileMain10HDR10 ||
                        level.profile == MediaCodecInfo.CodecProfileLevel.HEVCProfileMain10HDR10Plus) return "";
                }
            }
        }
        return "hdr_decoder_unavailable";
    }

    private final SurfaceView surface;
    private final Sink sink;
    private final Window window;
    private final int previousMode;

    AndroidHdrView(Context context, Activity activity, Sink sink) {
        this.sink = sink;
        surface = new SurfaceView(context);
        window = activity == null ? null : activity.getWindow();
        previousMode = window == null ? 0 : window.getColorMode();
        if (sink != null) surface.getHolder().addCallback(this);
    }

    @Override public View getView() { return surface; }
    @Override public void surfaceCreated(SurfaceHolder holder) {
        sink.attachHdr(this, holder.getSurface());
    }
    @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        // MediaCodec owns the producer geometry. The platform view sets the visible crop.
    }
    @Override public void surfaceDestroyed(SurfaceHolder holder) { sink.detachHdr(this); }
    void setHdr(boolean enabled) {
        if (window != null) window.setColorMode(enabled ? ActivityInfo.COLOR_MODE_HDR : previousMode);
    }
    @Override public void dispose() {
        surface.getHolder().removeCallback(this);
        if (sink != null) sink.detachHdr(this);
    }
}
