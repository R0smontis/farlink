package cn.crossdesk.mobile;

import android.media.MediaCodecInfo;
import android.media.MediaCodecList;
import android.media.MediaFormat;
import android.os.Build;
import android.util.Log;

final class HostHevc {
    private static final String TAG = "HostHevc";
    private HostHevc() {}

    // Probe before SDP. Do not announce a generic video/hevc component
    // unless it can actually accept an SDR Main Surface from this display.
    static boolean available() {
        return !encoders().isEmpty();
    }

    static java.util.Map<String, MediaCodecInfo.VideoCapabilities> encoders() {
        var result = new java.util.LinkedHashMap<String, MediaCodecInfo.VideoCapabilities>();
        try {
            for (MediaCodecInfo codec : new MediaCodecList(MediaCodecList.REGULAR_CODECS).getCodecInfos()) {
                if (!codec.isEncoder()) continue;
                if (Build.VERSION.SDK_INT >= 29) {
                    if (codec.isAlias() || codec.isSoftwareOnly() || !codec.isHardwareAccelerated()) continue;
                } else if (!codec.getName().startsWith("OMX.") || codec.getName().startsWith("OMX.google.")) {
                    continue;
                }
                try {
                    var caps = codec.getCapabilitiesForType(MediaFormat.MIMETYPE_VIDEO_HEVC);
                    boolean main = false, surface = false;
                    for (var profile : caps.profileLevels)
                        main |= profile.profile == MediaCodecInfo.CodecProfileLevel.HEVCProfileMain;
                    for (int color : caps.colorFormats)
                        surface |= color == MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface;
                    if (main && surface && caps.getVideoCapabilities() != null)
                        result.put(codec.getName(), caps.getVideoCapabilities());
                } catch (RuntimeException unsupported) { /* Skip this component. */ }
            }
        } catch (RuntimeException unavailable) {
            Log.w(TAG, "HEVC probe unavailable");
        }
        return result;
    }
}
