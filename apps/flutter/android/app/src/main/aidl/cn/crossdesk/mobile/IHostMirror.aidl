package cn.crossdesk.mobile;

import android.view.Surface;

// Only a non-secure default-display mirror and app-targeted keys.
// No generic commands, file access or binder forwarding.
interface IHostMirror {
    float attach(in Surface surface, int width, int height, int dpi, int fps) = 0;
    void detach() = 1;
    boolean target(String packageName) = 2;
    boolean key(int vk, boolean down) = 4;
    void destroy() = 16777114;
}
