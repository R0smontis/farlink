#include "farlink_native_plugin.h"
#include <gtk/gtk.h>
#if defined(GDK_WINDOWING_WAYLAND) && GTK_CHECK_VERSION(3, 24, 0)
#include <gdk/gdkwayland.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "farlink_core.h"

namespace {
constexpr char kNativeChannel[] = "cn.farlink.app/native";
constexpr char kHistoryChannel[] = "cn.farlink.app/connection-history";
constexpr size_t kMaximumTextureBytes = 512u * 1024u * 1024u;

using VideoCallbackSetter =
    void (*)(FarlinkCore*, FarlinkVideoFrameCallback, void*);

struct PixelFrame {
  uint32_t width = 0;
  uint32_t height = 0;
  std::vector<uint8_t> pixels;
};

uint8_t ClampByte(int value) {
  return static_cast<uint8_t>(std::clamp(value, 0, 255));
}

void ConvertNv12ToRgba(const uint8_t* nv12, size_t width, size_t height,
                       uint8_t* rgba) {
  const size_t stride = width * 4;
  const uint8_t* uv = nv12 + width * height;
  for (size_t row = 0; row < height; row += 2) {
    const uint8_t* y0 = nv12 + row * width;
    const uint8_t* y1 = y0 + width;
    uint8_t* dst0 = rgba + row * stride;
    uint8_t* dst1 = dst0 + stride;
    for (size_t col = 0; col < width; col += 2) {
      const int u = static_cast<int>(uv[col]) - 128;
      const int v = static_cast<int>(uv[col + 1]) - 128;
      const int r = 409 * v;
      const int g = -100 * u - 208 * v;
      const int b = 516 * u;
      for (size_t x = 0; x != 2; ++x) {
        const size_t offset = (col + x) * 4;
        auto write = [&](uint8_t y, uint8_t* pixel) {
          const int y_term = (y < 16 ? 0 : static_cast<int>(y) - 16) * 298 + 128;
          pixel[0] = ClampByte((y_term + r) >> 8);
          pixel[1] = ClampByte((y_term + g) >> 8);
          pixel[2] = ClampByte((y_term + b) >> 8);
          pixel[3] = 255;
        };
        write(y0[col + x], dst0 + offset);
        write(y1[col + x], dst1 + offset);
      }
    }
    uv += width;
  }
}

class VideoTextureState;

class VideoRegistry final {
 public:
  static VideoRegistry& Instance() {
    static VideoRegistry registry;
    return registry;
  }

  uintptr_t Insert(const std::shared_ptr<VideoTextureState>& state) {
    std::lock_guard lock(mutex_);
    const uintptr_t token = ++last_token_;
    states_.emplace(token, state);
    return token;
  }

  void Remove(uintptr_t token) {
    std::lock_guard lock(mutex_);
    states_.erase(token);
  }

  std::shared_ptr<VideoTextureState> Find(uintptr_t token) {
    std::lock_guard lock(mutex_);
    const auto found = states_.find(token);
    return found == states_.end() ? nullptr : found->second;
  }

 private:
  std::mutex mutex_;
  uintptr_t last_token_ = 0;
  std::unordered_map<uintptr_t, std::shared_ptr<VideoTextureState>> states_;
};

class VideoTextureState final {
 public:
  VideoTextureState(FlTextureRegistrar* registrar, FlPixelBufferTexture* texture,
                    std::string remote_id)
      : registrar_(registrar), texture_(texture), remote_id_(std::move(remote_id)) {}

  void Deactivate() {
    std::lock_guard lock(mutex_);
    active_ = false;
  }

  gboolean CopyPixels(const uint8_t** buffer, uint32_t* width,
                      uint32_t* height, GError**) {
    std::lock_guard lock(mutex_);
    if (!active_ || !latest_frame_) return FALSE;
    // Keep the published frame alive through Flutter's texture upload. The
    // callback may publish another frame concurrently, but the old buffer is
    // retained until the next raster acquisition.
    raster_frame_ = latest_frame_;
    *buffer = raster_frame_->pixels.data();
    *width = raster_frame_->width;
    *height = raster_frame_->height;
    return TRUE;
  }

  void Submit(const char* remote_id, const uint8_t* data, size_t size,
              int32_t width, int32_t height) {
    if (!remote_id || remote_id_ != remote_id || !data || width <= 0 ||
        height <= 0 || (width & 1) || (height & 1) || width > 16384 ||
        height > 16384) {
      return;
    }
    const size_t w = static_cast<size_t>(width);
    const size_t h = static_cast<size_t>(height);
    if (w > std::numeric_limits<size_t>::max() / h) return;
    const size_t pixels = w * h;
    if (pixels > std::numeric_limits<size_t>::max() / 4 ||
        pixels > std::numeric_limits<size_t>::max() - pixels / 2) {
      return;
    }
    const size_t required = pixels + pixels / 2;
    const size_t rgba_size = pixels * 4;
    if ((size != required && size != rgba_size) || rgba_size > kMaximumTextureBytes) return;

    {
      std::lock_guard lock(mutex_);
      if (!active_) return;
      std::shared_ptr<PixelFrame> writable;
      for (auto& candidate : frame_pool_) {
        if (!candidate) {
          candidate = std::make_shared<PixelFrame>();
          writable = candidate;
          break;
        }
        if (candidate.use_count() == 1) {
          writable = candidate;
          break;
        }
      }
      if (!writable) return;
      if (writable->pixels.size() < rgba_size) {
        try {
          writable->pixels.resize(rgba_size);
        } catch (...) {
          return;
        }
      }
      if (size == rgba_size) {
        // CoreVideoBridge's true-color output is tightly packed BGRA8.
        auto* out = writable->pixels.data();
        for (size_t i = 0; i < rgba_size; i += 4) {
          out[i] = data[i + 2];
          out[i + 1] = data[i + 1];
          out[i + 2] = data[i];
          out[i + 3] = data[i + 3];
        }
      } else {
        ConvertNv12ToRgba(data, w, h, writable->pixels.data());
      }
      writable->width = static_cast<uint32_t>(w);
      writable->height = static_cast<uint32_t>(h);
      latest_frame_ = std::move(writable);
    }

    // Texture notifications must be delivered on the GLib main context, not
    // from MiniRTC's decoder thread.
    auto pending_state = VideoRegistry::Instance().Find(token_);
    auto* pending = pending_state
                        ? new (std::nothrow)
                              std::shared_ptr<VideoTextureState>(
                                  std::move(pending_state))
                        : nullptr;
    if (pending) g_idle_add_full(
        G_PRIORITY_DEFAULT, [](gpointer data) -> gboolean {
          auto state = *static_cast<std::shared_ptr<VideoTextureState>*>(data);
          if (!state) return G_SOURCE_REMOVE;
          std::lock_guard lock(state->mutex_);
          if (state->active_ && state->registrar_ && state->texture_) {
            fl_texture_registrar_mark_texture_frame_available(
                state->registrar_, FL_TEXTURE(state->texture_));
          }
          return G_SOURCE_REMOVE;
        }, pending,
        [](gpointer data) {
          delete static_cast<std::shared_ptr<VideoTextureState>*>(data);
        });
  }

  void SetToken(uintptr_t token) { token_ = token; }

 private:
  std::mutex mutex_;
  FlTextureRegistrar* registrar_ = nullptr;
  FlPixelBufferTexture* texture_ = nullptr;
  std::string remote_id_;
  uintptr_t token_ = 0;
  bool active_ = true;
  std::array<std::shared_ptr<PixelFrame>, 3> frame_pool_{{
      std::make_shared<PixelFrame>(), std::make_shared<PixelFrame>(),
      std::make_shared<PixelFrame>()}};
  std::shared_ptr<PixelFrame> latest_frame_;
  std::shared_ptr<PixelFrame> raster_frame_;
};

typedef struct _FarlinkPixelBufferTexture FarlinkPixelBufferTexture;
typedef struct _FarlinkPixelBufferTextureClass FarlinkPixelBufferTextureClass;
struct _FarlinkPixelBufferTexture {
  FlPixelBufferTexture parent_instance;
  VideoTextureState* state;
};
struct _FarlinkPixelBufferTextureClass {
  FlPixelBufferTextureClass parent_class;
};
G_DEFINE_TYPE(FarlinkPixelBufferTexture, farlink_pixel_buffer_texture,
              fl_pixel_buffer_texture_get_type())

gboolean CopyPixels(FlPixelBufferTexture* texture, const uint8_t** buffer,
                    uint32_t* width, uint32_t* height, GError** error) {
  auto* self = reinterpret_cast<_FarlinkPixelBufferTexture*>(texture);
  return self->state ? self->state->CopyPixels(buffer, width, height, error)
                     : FALSE;
}

void farlink_pixel_buffer_texture_class_init(
    FarlinkPixelBufferTextureClass* klass) {
  // G_DEFINE_TYPE sets this pointer even when there is no parent vfunc to chain.
  static_cast<void>(farlink_pixel_buffer_texture_parent_class);
  FL_PIXEL_BUFFER_TEXTURE_CLASS(klass)->copy_pixels = CopyPixels;
}
void farlink_pixel_buffer_texture_init(FarlinkPixelBufferTexture*) {}

void OnVideoFrame(void* user_data, const char* remote_id, int32_t width,
                  int32_t height, const uint8_t* nv12_data, size_t nv12_size,
                  void*, uint64_t) {
  auto state = VideoRegistry::Instance().Find(
      reinterpret_cast<uintptr_t>(user_data));
  if (state) state->Submit(remote_id, nv12_data, nv12_size, width, height);
}

FlValue* MapValue(FlValue* args, const char* key) {
  if (!args || fl_value_get_type(args) != FL_VALUE_TYPE_MAP) return nullptr;
  return fl_value_lookup_string(args, key);
}

bool ReadString(FlValue* args, const char* key, std::string* output) {
  FlValue* value = MapValue(args, key);
  if (!value || fl_value_get_type(value) != FL_VALUE_TYPE_STRING) return false;
  const char* text = fl_value_get_string(value);
  if (!text) return false;
  *output = text;
  return true;
}

bool ReadInt64(FlValue* args, const char* key, int64_t* output) {
  FlValue* value = MapValue(args, key);
  if (!value || fl_value_get_type(value) != FL_VALUE_TYPE_INT) return false;
  *output = fl_value_get_int(value);
  return true;
}

int WindowDimension(FlValue* args, const char* key, int fallback, int minimum,
                    int available) {
  FlValue* value = MapValue(args, key);
  double requested = fallback;
  if (value && fl_value_get_type(value) == FL_VALUE_TYPE_FLOAT) {
    requested = fl_value_get_float(value);
  } else if (value && fl_value_get_type(value) == FL_VALUE_TYPE_INT) {
    requested = static_cast<double>(fl_value_get_int(value));
  }
  const double maximum = std::max<double>(minimum, available * 0.85);
  return static_cast<int>(std::clamp(std::isfinite(requested) ? requested : fallback,
                                     static_cast<double>(minimum), maximum));
}

}  // namespace

struct FarlinkNativePlugin::VideoRegistration {
  FarlinkCore* core = nullptr;
  VideoCallbackSetter setter = nullptr;
  uintptr_t token = 0;
  FlPixelBufferTexture* texture = nullptr;
  std::shared_ptr<VideoTextureState> state;
};

FarlinkNativePlugin::FarlinkNativePlugin(FlPluginRegistrar* registrar)
    : registrations_(g_hash_table_new_full(
          g_str_hash, g_str_equal, g_free,
          [](gpointer value) {
            auto* registration = static_cast<VideoRegistration*>(value);
            FlTexture* texture = registration->texture
                                     ? FL_TEXTURE(registration->texture)
                                     : nullptr;
            delete registration;
            if (texture) g_object_unref(texture);
          })) {
  // The primary FlView owns this plugin. Avoid a cycle back to that view.
  g_weak_ref_init(&main_view_, registrar ? fl_plugin_registrar_get_view(registrar) : nullptr);
  if (!registrar) return;
  texture_registrar_ = fl_plugin_registrar_get_texture_registrar(registrar);
  if (texture_registrar_) g_object_ref(texture_registrar_);
  FlBinaryMessenger* messenger = fl_plugin_registrar_get_messenger(registrar);
  if (!messenger) return;
  g_autoptr(FlStandardMethodCodec) codec = fl_standard_method_codec_new();
  channel_ = fl_method_channel_new(messenger, kNativeChannel,
                                   FL_METHOD_CODEC(codec));
  fl_method_channel_set_method_call_handler(
      channel_, [](FlMethodChannel*, FlMethodCall* call, gpointer user_data) {
        static_cast<FarlinkNativePlugin*>(user_data)->HandleMethodCall(nullptr,
                                                                         call);
      }, this, nullptr);
  history_channel_ = fl_method_channel_new(messenger, kHistoryChannel,
                                           FL_METHOD_CODEC(codec));
  fl_method_channel_set_method_call_handler(
      history_channel_, [](FlMethodChannel*, FlMethodCall* call, gpointer user_data) {
        static_cast<FarlinkNativePlugin*>(user_data)->HandleHistoryCall(call);
      }, this, nullptr);
}

FarlinkNativePlugin::~FarlinkNativePlugin() {
  CloseSessionWindow();
  if (history_channel_) {
    fl_method_channel_set_method_call_handler(history_channel_, nullptr, nullptr, nullptr);
    CloseHistoryWindow();
    g_object_unref(history_channel_);
  }
  g_weak_ref_clear(&main_view_);
  if (channel_) fl_method_channel_set_method_call_handler(channel_, nullptr,
                                                            nullptr, nullptr);
  while (g_hash_table_size(registrations_) != 0) {
    GHashTableIter iter;
    gpointer key = nullptr;
    g_hash_table_iter_init(&iter, registrations_);
    g_hash_table_iter_next(&iter, &key, nullptr);
    UnregisterVideoTexture(static_cast<const char*>(key), false);
  }
  if (registrations_) g_hash_table_unref(registrations_);
  if (channel_) g_object_unref(channel_);
  if (texture_registrar_) g_object_unref(texture_registrar_);
}

// GTK and Flutter platform messages share the main context. Only create a
// secondary FlView, never a second engine or another set of plugins.
int64_t FarlinkNativePlugin::OpenSecondaryView(FlValue* args, bool session) {
  if (session && session_window_) return session_view_id_;
  if (!session && history_window_) return history_view_id_;
  g_autoptr(FlView) main_view = static_cast<FlView*>(g_weak_ref_get(&main_view_));
  if (!main_view || gtk_widget_in_destruction(GTK_WIDGET(main_view))) return -1;
  GtkWidget* parent = gtk_widget_get_toplevel(GTK_WIDGET(main_view));
  if (!GTK_IS_WINDOW(parent) || gtk_widget_in_destruction(parent)) return -1;
  FlEngine* engine = fl_view_get_engine(main_view);
  if (!engine) return -1;

  GdkRectangle work{0, 0, 1440, 900};
  if (GdkWindow* surface = gtk_widget_get_window(parent)) {
    GdkMonitor* monitor = gdk_display_get_monitor_at_window(
        gtk_widget_get_display(parent), surface);
    if (monitor) gdk_monitor_get_workarea(monitor, &work);
  }
  const int min_width = std::min(480, work.width);
  const int min_height = std::min(320, work.height);
  const int width = WindowDimension(args, "width", 920, min_width, work.width);
  const int height = WindowDimension(args, "height", 600, min_height, work.height);
  std::string title;
  ReadString(args, "title", &title);
  GtkWidget* window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_title(GTK_WINDOW(window), title.empty()
      ? (session ? "Farlink 远控" : "连接记录") : title.c_str());
  if (session) {
    // Unlike a transient dialog, a session needs its own task switcher entry.
    // GTK 3 still uses WM_CLASS on X11. Set it before realizing the window.
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    gtk_window_set_wmclass(GTK_WINDOW(window), "farlink-control", "FarlinkControl");
    G_GNUC_END_IGNORE_DEPRECATIONS
    gtk_window_set_position(GTK_WINDOW(window), GTK_WIN_POS_CENTER);
  } else {
    gtk_window_set_transient_for(GTK_WINDOW(window), GTK_WINDOW(parent));
    gtk_window_set_destroy_with_parent(GTK_WINDOW(window), TRUE);
    gtk_window_set_position(GTK_WINDOW(window), GTK_WIN_POS_CENTER_ON_PARENT);
  }
  gtk_window_set_default_size(GTK_WINDOW(window), width, height);
  gtk_widget_set_size_request(window, min_width, min_height);
  if (GdkPixbuf* icon = gtk_window_get_icon(GTK_WINDOW(parent))) {
    gtk_window_set_icon(GTK_WINDOW(window), icon);
  }

  FlView* view = fl_view_new_for_engine(engine);
  if (view) gtk_container_add(GTK_CONTAINER(window), GTK_WIDGET(view));
  const int64_t id = view ? fl_view_get_id(view) : -1;
  if (id < 0 || id == fl_view_get_id(main_view)) {
    gtk_widget_destroy(window);
    return -1;
  }
  if (session) {
    session_window_ = window;
    session_view_id_ = id;
    gtk_widget_realize(window);
#if defined(GDK_WINDOWING_WAYLAND) && GTK_CHECK_VERSION(3, 24, 0)
    GdkWindow* surface = gtk_widget_get_window(window);
    if (surface && GDK_IS_WAYLAND_WINDOW(surface)) {
      gdk_wayland_window_set_application_id(surface, "cn.farlink.farlink_app.Control");
    }
#endif
    g_signal_connect(window, "delete-event", G_CALLBACK(RequestSessionClose), this);
    g_signal_connect(window, "notify::is-active", G_CALLBACK(SessionFocus), this);
    g_signal_connect(window, "window-state-event", G_CALLBACK(SessionState), this);
    g_signal_connect(window, "destroy", G_CALLBACK(SessionDestroyed), this);
  } else {
    history_window_ = window;
    history_view_id_ = id;
    g_signal_connect(window, "destroy", G_CALLBACK(HistoryDestroyed), this);
  }
  gtk_widget_show(GTK_WIDGET(view));
  gtk_widget_grab_focus(GTK_WIDGET(view));
  return id;
}

gboolean FarlinkNativePlugin::RequestSessionClose(GtkWidget* window, GdkEvent*, gpointer data) {
  auto* self = static_cast<FarlinkNativePlugin*>(data);
  if (self->session_window_ != window) return FALSE;
  fl_method_channel_invoke_method(self->channel_, "onSessionWindowCloseRequested",
                                  nullptr, nullptr, nullptr, nullptr);
  return TRUE;  // Dart owns the disconnect confirmation and view teardown.
}

void FarlinkNativePlugin::SessionFocus(GObject* window, GParamSpec*, gpointer data) {
  auto* self = static_cast<FarlinkNativePlugin*>(data);
  if (self->session_window_ != GTK_WIDGET(window)) return;
  g_autoptr(FlValue) args = fl_value_new_map();
  fl_value_set_string_take(args, "focused",
      fl_value_new_bool(gtk_window_is_active(GTK_WINDOW(window))));
  fl_method_channel_invoke_method(self->channel_, "onSessionWindowFocusChanged",
                                  args, nullptr, nullptr, nullptr);
}

gboolean FarlinkNativePlugin::SessionState(GtkWidget* window, GdkEventWindowState* event,
                                           gpointer data) {
  auto* self = static_cast<FarlinkNativePlugin*>(data);
  if (self->session_window_ == window &&
      (event->changed_mask & GDK_WINDOW_STATE_FULLSCREEN)) {
    g_autoptr(FlValue) args = fl_value_new_map();
    fl_value_set_string_take(args, "fullscreen",
        fl_value_new_bool((event->new_window_state & GDK_WINDOW_STATE_FULLSCREEN) != 0));
    fl_method_channel_invoke_method(self->channel_, "onSessionFullscreenChanged",
                                    args, nullptr, nullptr, nullptr);
  }
  return FALSE;
}

void FarlinkNativePlugin::SessionDestroyed(GtkWidget* window, gpointer data) {
  auto* self = static_cast<FarlinkNativePlugin*>(data);
  if (self->session_window_ != window) return;
  self->session_window_ = nullptr;
  self->session_view_id_ = -1;
  self->restore_width_ = self->restore_height_ = 0;
}

void FarlinkNativePlugin::CloseSessionWindow() {
  if (!session_window_) return;
  GtkWidget* window = session_window_;
  g_signal_handlers_disconnect_by_data(window, this);
  SessionDestroyed(window, this);
  gtk_widget_hide(window);
  gtk_widget_destroy(window);
}

void FarlinkNativePlugin::SetSmallSession(FlValue* args) {
  if (!session_window_) return;
  FlValue* enabled = MapValue(args, "enabled");
  if (!enabled || fl_value_get_type(enabled) != FL_VALUE_TYPE_BOOL) return;
  const bool small = fl_value_get_bool(enabled);
  FlValue* value = MapValue(args, "opacity");
  const double opacity = value && fl_value_get_type(value) == FL_VALUE_TYPE_FLOAT
      ? fl_value_get_float(value) : 1.0;
  gtk_widget_set_opacity(session_window_, small && std::isfinite(opacity)
      ? std::clamp(opacity, 0.3, 1.0) : 1.0);
  auto* window = GTK_WINDOW(session_window_);
  gtk_window_set_keep_above(window, small);
  if (small && !restore_width_) {
    gtk_window_get_size(window, &restore_width_, &restore_height_);
    gtk_widget_set_size_request(session_window_, 320, 200);
    gtk_window_resize(window, 440, 276);
  } else if (!small && restore_width_) {
    gtk_widget_set_size_request(session_window_, 480, 320);
    gtk_window_resize(window, restore_width_, restore_height_);
    restore_width_ = restore_height_ = 0;
  }
}

void FarlinkNativePlugin::HistoryDestroyed(GtkWidget* widget, gpointer user_data) {
  auto* self = static_cast<FarlinkNativePlugin*>(user_data);
  if (widget != self->history_window_) return;
  const int64_t id = self->history_view_id_;
  self->history_window_ = nullptr;
  self->history_view_id_ = -1;
  // A transient can also be destroyed as the main window is torn down.
  g_autoptr(FlView) main_view = static_cast<FlView*>(g_weak_ref_get(&self->main_view_));
  if (!main_view || gtk_widget_in_destruction(GTK_WIDGET(main_view)) ||
      !fl_view_get_engine(main_view)) return;
  g_autoptr(FlValue) value = fl_value_new_int(id);
  fl_method_channel_invoke_method(self->history_channel_, "closed", value,
                                  nullptr, nullptr, nullptr);
}

void FarlinkNativePlugin::CloseHistoryWindow() {
  if (!history_window_) return;
  GtkWidget* window = history_window_;
  history_window_ = nullptr;
  history_view_id_ = -1;
  // A Dart-initiated close has already revoked this view. Never call back
  // into a shutting-down engine or leave a pointer to this plugin in GTK.
  g_signal_handlers_disconnect_by_data(window, this);
  gtk_widget_hide(window);
  gtk_widget_destroy(window);
}

void FarlinkNativePlugin::HandleHistoryCall(FlMethodCall* call) {
  if (!g_main_context_is_owner(g_main_context_default())) {
    fl_method_call_respond_error(call, "wrong_thread",
                                 "History requires the GTK main context", nullptr, nullptr);
    return;
  }
  const char* method = fl_method_call_get_name(call);
  FlValue* args = fl_method_call_get_args(call);
  if (g_strcmp0(method, "open") == 0) {
    const int64_t id = OpenSecondaryView(args, false);
    g_autoptr(FlValue) value = id >= 0 ? fl_value_new_int(id) : fl_value_new_null();
    // Return the ID before mapping the window. A GTK allocation may wait
    // for a frame, and Dart needs the ID to attach its view first.
    if (!fl_method_call_respond_success(call, value, nullptr)) {
      if (history_view_id_ == id) CloseHistoryWindow();
      return;
    }
    if (history_window_ && history_view_id_ == id) {
      gtk_window_present(GTK_WINDOW(history_window_));
    }
  } else if (g_strcmp0(method, "close") == 0) {
    int64_t id = -1;
    if (ReadInt64(args, "viewId", &id) && id == history_view_id_) {
      CloseHistoryWindow();
    }
    fl_method_call_respond_success(call, nullptr, nullptr);
  } else {
    fl_method_call_respond_not_implemented(call, nullptr);
  }
}

int64_t FarlinkNativePlugin::RegisterVideoTexture(const char* remote_id,
                                                  int64_t core_address,
                                                  int64_t setter_address) {
  if (!texture_registrar_ || !remote_id || !*remote_id || core_address <= 0 ||
      setter_address <= 0) return -1;
  auto* core = reinterpret_cast<FarlinkCore*>(
      static_cast<uintptr_t>(core_address));
  auto setter = reinterpret_cast<VideoCallbackSetter>(
      static_cast<uintptr_t>(setter_address));
  auto* existing = static_cast<VideoRegistration*>(
      g_hash_table_lookup(registrations_, remote_id));
  if (existing && existing->core == core && existing->setter == setter) {
    return fl_texture_get_id(FL_TEXTURE(existing->texture));
  }
  if (existing) UnregisterVideoTexture(remote_id, existing->core == core);

  auto* texture = FL_PIXEL_BUFFER_TEXTURE(g_object_new(
      farlink_pixel_buffer_texture_get_type(), nullptr));
  if (!texture) return -1;
  std::shared_ptr<VideoTextureState> state;
  try {
    state = std::make_shared<VideoTextureState>(texture_registrar_, texture,
                                                 remote_id);
  } catch (const std::bad_alloc&) {
    g_object_unref(texture);
    return -1;
  }
  reinterpret_cast<_FarlinkPixelBufferTexture*>(texture)->state = state.get();
  if (!fl_texture_registrar_register_texture(texture_registrar_,
                                              FL_TEXTURE(texture))) {
    g_object_unref(texture);
    return -1;
  }
  auto registration = std::make_unique<VideoRegistration>();
  registration->core = core;
  registration->setter = setter;
  registration->texture = texture;
  registration->state = std::move(state);
  const uintptr_t token = VideoRegistry::Instance().Insert(registration->state);
  registration->token = token;
  registration->state->SetToken(token);
  const int64_t texture_id = fl_texture_get_id(FL_TEXTURE(texture));
  g_hash_table_insert(registrations_, g_strdup(remote_id), registration.release());
  setter(core, OnVideoFrame, reinterpret_cast<void*>(token));
  return texture_id;
}

void FarlinkNativePlugin::UnregisterVideoTexture(const char* remote_id,
                                                  bool detach_core) {
  if (!remote_id) return;
  auto* registration = static_cast<VideoRegistration*>(
      g_hash_table_lookup(registrations_, remote_id));
  if (!registration) return;
  registration->state->Deactivate();
  if (detach_core && registration->setter)
    registration->setter(registration->core, nullptr, nullptr);
  VideoRegistry::Instance().Remove(registration->token);
  if (texture_registrar_ && registration->texture)
    fl_texture_registrar_unregister_texture(texture_registrar_,
                                            FL_TEXTURE(registration->texture));
  g_hash_table_remove(registrations_, remote_id);
}

void FarlinkNativePlugin::HandleMethodCall(FlMethodChannel*, FlMethodCall* call) {
  const char* method = fl_method_call_get_name(call);
  FlValue* args = fl_method_call_get_args(call);
  g_autoptr(FlValue) response = nullptr;
  if (g_strcmp0(method, "openSessionWindow") == 0) {
    FlValue* separate = MapValue(args, "independentIcon");
    if (session_window_ || (separate && fl_value_get_type(separate) == FL_VALUE_TYPE_BOOL &&
                            fl_value_get_bool(separate))) {
      const int64_t id = OpenSecondaryView(args, true);
      if (id >= 0) {
        std::string title;
        if (ReadString(args, "title", &title) && !title.empty()) {
          gtk_window_set_title(GTK_WINDOW(session_window_), title.c_str());
        }
        response = fl_value_new_int(id);
        gtk_window_present(GTK_WINDOW(session_window_));
      }
    }
  } else if (g_strcmp0(method, "closeSessionWindow") == 0) {
    CloseSessionWindow();
  } else if (g_strcmp0(method, "focusSessionWindow") == 0) {
    if (session_window_) gtk_window_present(GTK_WINDOW(session_window_));
  } else if (g_strcmp0(method, "setSessionIcon") == 0) {
    int64_t view_id = -1;
    FlValue* png = MapValue(args, "png");
    if (session_window_ && ReadInt64(args, "viewId", &view_id) &&
        session_view_id_ == view_id && png &&
        fl_value_get_type(png) == FL_VALUE_TYPE_UINT8_LIST) {
      const size_t size = fl_value_get_length(png);
      if (size == 0) {
        gtk_window_set_icon(GTK_WINDOW(session_window_), nullptr);
      } else if (size <= 256 * 1024) {
        g_autoptr(GdkPixbufLoader) loader = gdk_pixbuf_loader_new_with_type("png", nullptr);
        if (loader) {
          const gboolean read = gdk_pixbuf_loader_write(
              loader, fl_value_get_uint8_list(png), size, nullptr);
          if (gdk_pixbuf_loader_close(loader, nullptr) && read) {
            if (GdkPixbuf* icon = gdk_pixbuf_loader_get_pixbuf(loader)) {
              gtk_window_set_icon(GTK_WINDOW(session_window_), icon);
            }
          }
        }
      }
    }
  } else if (g_strcmp0(method, "setSessionWindowTitle") == 0) {
    std::string title;
    if (session_window_ && ReadString(args, "title", &title))
      gtk_window_set_title(GTK_WINDOW(session_window_), title.c_str());
  } else if (g_strcmp0(method, "setSessionFullscreen") == 0) {
    FlValue* enabled = MapValue(args, "enabled");
    if (session_window_ && enabled && fl_value_get_type(enabled) == FL_VALUE_TYPE_BOOL) {
      if (fl_value_get_bool(enabled)) {
        gtk_window_fullscreen(GTK_WINDOW(session_window_));
      } else {
        gtk_window_unfullscreen(GTK_WINDOW(session_window_));
      }
    }
  } else if (g_strcmp0(method, "setSmallWindowMode") == 0) {
    SetSmallSession(args);
  } else if (g_strcmp0(method, "openAboutWindow") == 0) {
    static GtkWidget* about = nullptr;
    if (!about) {
      std::string version;
      ReadString(args, "version", &version);
      about = gtk_window_new(GTK_WINDOW_TOPLEVEL);
      g_object_add_weak_pointer(G_OBJECT(about), reinterpret_cast<gpointer*>(&about));
      gtk_window_set_title(GTK_WINDOW(about), "关于 Farlink");
      gtk_window_set_resizable(GTK_WINDOW(about), FALSE);
      gtk_window_set_position(GTK_WINDOW(about), GTK_WIN_POS_CENTER);
      GtkWidget* column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
      gtk_container_set_border_width(GTK_CONTAINER(column), 28);
      gtk_container_add(GTK_CONTAINER(about), column);
      GtkWidget* title = gtk_label_new(nullptr);
      gtk_label_set_markup(GTK_LABEL(title), "<span size='xx-large'><b>Farlink</b></span>");
      gtk_container_add(GTK_CONTAINER(column), title);
      gtk_container_add(GTK_CONTAINER(column), gtk_label_new(("V" + version).c_str()));
      const char* entries[][2] = {
        {"github.com/R0smontis/farlink", "https://github.com/R0smontis/farlink"},
        {"使用指南", "https://github.com/R0smontis/farlink/blob/main/docs/USER_GUIDE.md"},
        {"《隐私政策》", "https://github.com/R0smontis/farlink/blob/main/PRIVACY.md"},
        {"《开源许可协议》", "https://github.com/R0smontis/farlink/blob/main/LICENSE"},
        {"第三方版权声明", "https://github.com/R0smontis/minirtc/blob/main/THIRD_PARTY_NOTICES.md"}};
      for (const auto& link : entries)
        gtk_container_add(GTK_CONTAINER(column), gtk_link_button_new_with_label(link[1], link[0]));
      gtk_widget_show_all(about);
    }
    gtk_window_present(GTK_WINDOW(about));
    response = fl_value_new_int(-1);
  } else if (g_strcmp0(method, "registerVideoTexture") == 0) {
    std::string remote_id;
    int64_t core_address = 0, setter_address = 0;
    if (ReadString(args, "remoteId", &remote_id) && remote_id.find('\0') == std::string::npos &&
        ReadInt64(args, "coreHandleAddress", &core_address) &&
        ReadInt64(args, "videoCallbackSetterAddress", &setter_address)) {
      const int64_t texture_id = RegisterVideoTexture(
          remote_id.c_str(), core_address, setter_address);
      response = texture_id >= 0 ? fl_value_new_int(texture_id) : fl_value_new_null();
    } else {
      response = fl_value_new_null();
    }
  } else if (g_strcmp0(method, "unregisterVideoTexture") == 0) {
    std::string remote_id;
    if (ReadString(args, "remoteId", &remote_id))
      UnregisterVideoTexture(remote_id.c_str(), true);
    response = fl_value_new_null();
  } else if (g_strcmp0(method, "shellDragView") == 0) {
    response = fl_value_new_bool(false);
  } else if (g_strcmp0(method, "windowDisplayPixels") == 0) {
    response = fl_value_new_null();
  } else {
    // Optional platform-specific actions unsupported by this window manager.
    response = fl_value_new_null();
  }
  g_autoptr(GError) error = nullptr;
  if (!fl_method_call_respond_success(call, response, &error) && error)
    g_warning("Failed to respond to %s: %s", method, error->message);
}
