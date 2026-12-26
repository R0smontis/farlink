package cn.crossdesk.mobile;

import android.app.Application;
import io.flutter.embedding.engine.renderer.FlutterRenderer;

/** Local MuMu preview only, paired with the non-Impeller manifest. */
public final class PreviewApplication extends Application {
    @Override public void onCreate() {
        super.onCreate();
        // SurfaceTexture honors the decoder crop when the coded buffer is padded.
        FlutterRenderer.debugForceSurfaceProducerGlTextures = true;
    }
}
