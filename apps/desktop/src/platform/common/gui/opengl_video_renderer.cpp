#include "platform/common/gui/opengl_video_renderer.h"

#if !defined(_WIN32) && !defined(__linux__)
#error "OpenGlVideoRenderer is only available on Windows and Linux"
#endif

#if defined(_WIN32)
#include <windows.h>
#include <unknwn.h>
#include <cstdlib>
#elif defined(__linux__)
#include <dlfcn.h>
#endif

#include <GL/gl.h>
#include <GL/glext.h>
#if defined(__linux__)
#include <GL/glx.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>
#include <utility>

#include "rd_log.h"
#include "platform/common/gui/cuda_opengl_interop.h"
#include "platform/common/gui/native_video_frame_ref.h"
#if defined(USE_CUDA) && USE_CUDA &&                                      \
    (defined(_WIN32) ||                                                  \
     (defined(__linux__) && (defined(__x86_64__) || defined(__amd64__))))
#define CROSSDESK_OPENGL_CUDA_INTEROP 1
#else
#define CROSSDESK_OPENGL_CUDA_INTEROP 0
#endif

namespace crossdesk {
namespace {

constexpr size_t kFrameSlotCount = 3;
#if CROSSDESK_OPENGL_CUDA_INTEROP
constexpr size_t kCudaUploadSlotCount = 3;

#endif
#if defined(_WIN32)
using PFNWGLSWAPINTERVALEXTPROC = BOOL(WINAPI *)(int interval);
using PFNWGLDXOPENDEVICENVPROC = HANDLE(WINAPI *)(void *dxDevice);
using PFNWGLDXCLOSEDEVICENVPROC = BOOL(WINAPI *)(HANDLE hDevice);
using PFNWGLDXREGISTEROBJECTNVPROC = HANDLE(WINAPI *)(
    HANDLE hDevice, void *dxObject, GLuint name, GLenum type, GLenum access);
using PFNWGLDXUNREGISTEROBJECTNVPROC = BOOL(WINAPI *)(HANDLE hDevice,
                                                      HANDLE hObject);
using PFNWGLDXLOCKOBJECTSNVPROC = BOOL(WINAPI *)(HANDLE hDevice, GLint count,
                                                 HANDLE *hObjects);
using PFNWGLDXUNLOCKOBJECTSNVPROC = BOOL(WINAPI *)(HANDLE hDevice, GLint count,
                                                   HANDLE *hObjects);
constexpr GLenum kWglAccessReadOnlyNv = 0x00000000u;
constexpr size_t kMaxD3D11InteropTextures = 8;

bool EnvFlagEnabled(const char *name) {
  const char *value = std::getenv(name);
  return value && value[0] != '\0' && std::strcmp(value, "0") != 0;
}

bool EnvFlagDisabled(const char *name) {
  const char *value = std::getenv(name);
  return value && value[0] != '\0' && std::strcmp(value, "0") == 0;
}
#endif

enum class SlotUse {
  available,
  pending,
  uploading,
};

struct FrameSlot {
  std::vector<unsigned char> bytes;
  NativeVideoFrameRef native_frame;
  int width = 0;
  int height = 0;
  std::string remote_id;
  uint64_t sequence = 0;
  VideoLatencyFrame timing;
  SlotUse use = SlotUse::available;
  bool valid = false;
};

struct SharedFrameState {
  mutable std::mutex mutex;
  std::array<FrameSlot, kFrameSlotCount> slots;
  std::string selected_stream;
  uint64_t next_sequence = 1;
  NativeVideoFrameRef latest_native_frame;
  std::string latest_native_stream;
  int latest_native_width = 0;
  int latest_native_height = 0;
  uint64_t latest_native_sequence = 0;
};

template <typename T> bool LoadOpenGlFunction(T *function, const char *name) {
#if defined(_WIN32)
  PROC address = wglGetProcAddress(name);
  if (address == nullptr || address == reinterpret_cast<PROC>(1) ||
      address == reinterpret_cast<PROC>(2) ||
      address == reinterpret_cast<PROC>(3) ||
      address == reinterpret_cast<PROC>(-1)) {
    HMODULE module = GetModuleHandleW(L"opengl32.dll");
    address = module ? GetProcAddress(module, name) : nullptr;
  }
  *function = reinterpret_cast<T>(address);
#elif defined(__linux__)
  void *address = dlsym(RTLD_DEFAULT, name);
  if (address == nullptr) {
    address = reinterpret_cast<void *>(
        glXGetProcAddressARB(reinterpret_cast<const GLubyte *>(name)));
  }
  *function = reinterpret_cast<T>(address);
#endif
  return *function != nullptr;
}

struct OpenGlFunctions {
  PFNGLACTIVETEXTUREPROC active_texture = nullptr;
  PFNGLATTACHSHADERPROC attach_shader = nullptr;
  PFNGLBINDBUFFERPROC bind_buffer = nullptr;
  PFNGLBUFFERDATAPROC buffer_data = nullptr;
  PFNGLCOMPILESHADERPROC compile_shader = nullptr;
  PFNGLCREATEPROGRAMPROC create_program = nullptr;
  PFNGLCREATESHADERPROC create_shader = nullptr;
  PFNGLDELETEBUFFERSPROC delete_buffers = nullptr;
  PFNGLDELETEPROGRAMPROC delete_program = nullptr;
  PFNGLDELETESHADERPROC delete_shader = nullptr;
  PFNGLDISABLEVERTEXATTRIBARRAYPROC disable_vertex_attrib_array = nullptr;
  PFNGLENABLEVERTEXATTRIBARRAYPROC enable_vertex_attrib_array = nullptr;
  PFNGLGENBUFFERSPROC gen_buffers = nullptr;
  PFNGLGETATTRIBLOCATIONPROC get_attrib_location = nullptr;
  PFNGLGETPROGRAMINFOLOGPROC get_program_info_log = nullptr;
  PFNGLGETPROGRAMIVPROC get_program_iv = nullptr;
  PFNGLGETSHADERINFOLOGPROC get_shader_info_log = nullptr;
  PFNGLGETSHADERIVPROC get_shader_iv = nullptr;
  PFNGLGETUNIFORMLOCATIONPROC get_uniform_location = nullptr;
  PFNGLGETVERTEXATTRIBIVPROC get_vertex_attrib_iv = nullptr;
  PFNGLGETVERTEXATTRIBPOINTERVPROC get_vertex_attrib_pointer_v = nullptr;
  PFNGLLINKPROGRAMPROC link_program = nullptr;
  PFNGLSHADERSOURCEPROC shader_source = nullptr;
  PFNGLUNIFORM1FPROC uniform_1f = nullptr;
  PFNGLUNIFORM1IPROC uniform_1i = nullptr;
  PFNGLUNIFORM2FPROC uniform_2f = nullptr;
  PFNGLUNIFORM4FPROC uniform_4f = nullptr;
  PFNGLUSEPROGRAMPROC use_program = nullptr;
  PFNGLVERTEXATTRIBPOINTERPROC vertex_attrib_pointer = nullptr;
  PFNGLGENVERTEXARRAYSPROC gen_vertex_arrays = nullptr;
  PFNGLDELETEVERTEXARRAYSPROC delete_vertex_arrays = nullptr;
  PFNGLBINDVERTEXARRAYPROC bind_vertex_array = nullptr;
  PFNGLGENFRAMEBUFFERSPROC gen_framebuffers = nullptr;
  PFNGLDELETEFRAMEBUFFERSPROC delete_framebuffers = nullptr;
  PFNGLBINDFRAMEBUFFERPROC bind_framebuffer = nullptr;
  PFNGLFRAMEBUFFERTEXTURE2DPROC framebuffer_texture_2d = nullptr;
  PFNGLCHECKFRAMEBUFFERSTATUSPROC check_framebuffer_status = nullptr;
#if CROSSDESK_OPENGL_CUDA_INTEROP
  PFNGLFENCESYNCPROC fence_sync = nullptr;
  PFNGLCLIENTWAITSYNCPROC client_wait_sync = nullptr;
  PFNGLDELETESYNCPROC delete_sync = nullptr;
#endif
#if defined(_WIN32)
  PFNWGLSWAPINTERVALEXTPROC wgl_swap_interval = nullptr;
  PFNWGLDXOPENDEVICENVPROC wgl_dx_open_device = nullptr;
  PFNWGLDXCLOSEDEVICENVPROC wgl_dx_close_device = nullptr;
  PFNWGLDXREGISTEROBJECTNVPROC wgl_dx_register_object = nullptr;
  PFNWGLDXUNREGISTEROBJECTNVPROC wgl_dx_unregister_object = nullptr;
  PFNWGLDXLOCKOBJECTSNVPROC wgl_dx_lock_objects = nullptr;
  PFNWGLDXUNLOCKOBJECTSNVPROC wgl_dx_unlock_objects = nullptr;
#endif

  bool Load() {
    return LoadOpenGlFunction(&active_texture, "glActiveTexture") &&
           LoadOpenGlFunction(&attach_shader, "glAttachShader") &&
           LoadOpenGlFunction(&bind_buffer, "glBindBuffer") &&
           LoadOpenGlFunction(&buffer_data, "glBufferData") &&
           LoadOpenGlFunction(&compile_shader, "glCompileShader") &&
           LoadOpenGlFunction(&create_program, "glCreateProgram") &&
           LoadOpenGlFunction(&create_shader, "glCreateShader") &&
           LoadOpenGlFunction(&delete_buffers, "glDeleteBuffers") &&
           LoadOpenGlFunction(&delete_program, "glDeleteProgram") &&
           LoadOpenGlFunction(&delete_shader, "glDeleteShader") &&
           LoadOpenGlFunction(&disable_vertex_attrib_array,
                              "glDisableVertexAttribArray") &&
           LoadOpenGlFunction(&enable_vertex_attrib_array,
                              "glEnableVertexAttribArray") &&
           LoadOpenGlFunction(&gen_buffers, "glGenBuffers") &&
           LoadOpenGlFunction(&get_attrib_location, "glGetAttribLocation") &&
           LoadOpenGlFunction(&get_program_info_log, "glGetProgramInfoLog") &&
           LoadOpenGlFunction(&get_program_iv, "glGetProgramiv") &&
           LoadOpenGlFunction(&get_shader_info_log, "glGetShaderInfoLog") &&
           LoadOpenGlFunction(&get_shader_iv, "glGetShaderiv") &&
           LoadOpenGlFunction(&get_uniform_location, "glGetUniformLocation") &&
           LoadOpenGlFunction(&get_vertex_attrib_iv, "glGetVertexAttribiv") &&
           LoadOpenGlFunction(&get_vertex_attrib_pointer_v,
                              "glGetVertexAttribPointerv") &&
           LoadOpenGlFunction(&link_program, "glLinkProgram") &&
           LoadOpenGlFunction(&shader_source, "glShaderSource") &&
           LoadOpenGlFunction(&uniform_1f, "glUniform1f") &&
           LoadOpenGlFunction(&uniform_1i, "glUniform1i") &&
           LoadOpenGlFunction(&uniform_2f, "glUniform2f") &&
           LoadOpenGlFunction(&uniform_4f, "glUniform4f") &&
           LoadOpenGlFunction(&use_program, "glUseProgram") &&
           LoadOpenGlFunction(&vertex_attrib_pointer, "glVertexAttribPointer");
  }

  bool LoadFramebufferFunctions() {
    return LoadOpenGlFunction(&gen_framebuffers, "glGenFramebuffers") &&
           LoadOpenGlFunction(&delete_framebuffers, "glDeleteFramebuffers") &&
           LoadOpenGlFunction(&bind_framebuffer, "glBindFramebuffer") &&
           LoadOpenGlFunction(&framebuffer_texture_2d, "glFramebufferTexture2D") &&
           LoadOpenGlFunction(&check_framebuffer_status,
                              "glCheckFramebufferStatus");
  }

  bool LoadVertexArrayFunctions() {
    return LoadOpenGlFunction(&gen_vertex_arrays, "glGenVertexArrays") &&
           LoadOpenGlFunction(&delete_vertex_arrays, "glDeleteVertexArrays") &&
           LoadOpenGlFunction(&bind_vertex_array, "glBindVertexArray");
  }

#if CROSSDESK_OPENGL_CUDA_INTEROP
  bool LoadSyncFunctions() {
    return LoadOpenGlFunction(&fence_sync, "glFenceSync") &&
           LoadOpenGlFunction(&client_wait_sync, "glClientWaitSync") &&
           LoadOpenGlFunction(&delete_sync, "glDeleteSync");
  }
#endif
#if defined(_WIN32)
  bool LoadWindowsExtensions() {
    LoadOpenGlFunction(&wgl_swap_interval, "wglSwapIntervalEXT");
    return LoadOpenGlFunction(&wgl_dx_open_device, "wglDXOpenDeviceNV") &&
           LoadOpenGlFunction(&wgl_dx_close_device, "wglDXCloseDeviceNV") &&
           LoadOpenGlFunction(&wgl_dx_register_object,
                              "wglDXRegisterObjectNV") &&
           LoadOpenGlFunction(&wgl_dx_unregister_object,
                              "wglDXUnregisterObjectNV") &&
           LoadOpenGlFunction(&wgl_dx_lock_objects, "wglDXLockObjectsNV") &&
           LoadOpenGlFunction(&wgl_dx_unlock_objects, "wglDXUnlockObjectsNV");
  }
#endif
};

GLuint CompileShader(const OpenGlFunctions &gl, GLenum type,
                     const char *source) {
  const GLuint shader = gl.create_shader(type);
  if (shader == 0) {
    return 0;
  }
  gl.shader_source(shader, 1, &source, nullptr);
  gl.compile_shader(shader);

  GLint compiled = GL_FALSE;
  gl.get_shader_iv(shader, GL_COMPILE_STATUS, &compiled);
  if (compiled == GL_TRUE) {
    return shader;
  }

  GLint log_length = 0;
  gl.get_shader_iv(shader, GL_INFO_LOG_LENGTH, &log_length);
  std::string log(static_cast<size_t>(std::max(log_length, 1)), '\0');
  GLsizei written = 0;
  gl.get_shader_info_log(shader, static_cast<GLsizei>(log.size()), &written,
                         log.data());
  if (written >= 0 && static_cast<size_t>(written) < log.size()) {
    log.resize(static_cast<size_t>(written));
  }
  LOG_ERROR("OpenGL NV12 {} shader compilation failed: {}",
            type == GL_VERTEX_SHADER ? "vertex" : "fragment", log);
  gl.delete_shader(shader);
  return 0;
}

bool IsEnabled(GLenum capability) { return glIsEnabled(capability) == GL_TRUE; }

bool HasOpenGlExtension(const char *extensions, const char *extension) {
  if (!extensions) {
    return false;
  }
  const size_t length = std::strlen(extension);
  for (const char *match = std::strstr(extensions, extension); match;
       match = std::strstr(match + length, extension)) {
    if ((match == extensions || match[-1] == ' ') &&
        (match[length] == '\0' || match[length] == ' ')) {
      return true;
    }
  }
  return false;
}

void RestoreCapability(GLenum capability, bool enabled) {
  if (enabled) {
    glEnable(capability);
  } else {
    glDisable(capability);
  }
}

struct VertexAttribState {
  GLint enabled = GL_FALSE;
  GLint size = 4;
  GLint stride = 0;
  GLint type = GL_FLOAT;
  GLint normalized = GL_FALSE;
  GLint buffer = 0;
  void *pointer = nullptr;
};

VertexAttribState CaptureVertexAttrib(const OpenGlFunctions &gl, GLuint index) {
  VertexAttribState state;
  gl.get_vertex_attrib_iv(index, GL_VERTEX_ATTRIB_ARRAY_ENABLED,
                          &state.enabled);
  gl.get_vertex_attrib_iv(index, GL_VERTEX_ATTRIB_ARRAY_SIZE, &state.size);
  gl.get_vertex_attrib_iv(index, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &state.stride);
  gl.get_vertex_attrib_iv(index, GL_VERTEX_ATTRIB_ARRAY_TYPE, &state.type);
  gl.get_vertex_attrib_iv(index, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED,
                          &state.normalized);
  gl.get_vertex_attrib_iv(index, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING,
                          &state.buffer);
  gl.get_vertex_attrib_pointer_v(index, GL_VERTEX_ATTRIB_ARRAY_POINTER,
                                 &state.pointer);
  return state;
}

void RestoreVertexAttrib(const OpenGlFunctions &gl, GLuint index,
                         const VertexAttribState &state) {
  if (state.buffer != 0 || state.pointer != nullptr) {
    gl.bind_buffer(GL_ARRAY_BUFFER, static_cast<GLuint>(state.buffer));
    gl.vertex_attrib_pointer(index, state.size, static_cast<GLenum>(state.type),
                             static_cast<GLboolean>(state.normalized),
                             state.stride, state.pointer);
  }
  if (state.enabled == GL_TRUE) {
    gl.enable_vertex_attrib_array(index);
  } else {
    gl.disable_vertex_attrib_array(index);
  }
}

void RecordReplacedStage(const VideoLatencyFrame &timing,
                         VideoLatencyFrame::Clock::time_point now) {
  if (!timing.stats) {
    return;
  }
  timing.stats->MutableRenderStages().replaced.fetch_add(
      1, std::memory_order_relaxed);
  timing.MarkStage(VideoFrameStage::replaced, now);
}

void RecordBusyStage(const VideoLatencyFrame &timing,
                     VideoLatencyFrame::Clock::time_point now) {
  if (!timing.stats) {
    return;
  }
  timing.stats->MutableRenderStages().busy_drop.fetch_add(
      1, std::memory_order_relaxed);
  timing.MarkStage(VideoFrameStage::busy, now);
}

void RecordAcceptedStage(const VideoLatencyFrame &timing,
                         VideoLatencyFrame::Clock::time_point now) {
  if (!timing.stats) {
    return;
  }
  timing.stats->MutableRenderStages().submitted.fetch_add(
      1, std::memory_order_relaxed);
  timing.MarkStage(VideoFrameStage::accepted, now);
}

} // namespace

struct OpenGlVideoRenderer::Impl {
  OpenGlFunctions gl;
  std::shared_ptr<SharedFrameState> frames =
      std::make_shared<SharedFrameState>();
  std::atomic<bool> ready{false};
  GLuint program = 0;
  GLuint vertex_buffer = 0;
  GLuint vertex_array = 0;
  bool modern_gl = false;
  GLuint y_texture = 0;
  GLuint uv_texture = 0;
  GLint position_location = -1;
  GLint texcoord_location = -1;
  GLint y_texture_location = -1;
  GLint uv_texture_location = -1;
  GLint target_size_location = -1;
  GLint video_rect_location = -1;
  GLint corner_radius_location = -1;
  GLint video_enabled_location = -1;
  GLint source_size_location = -1;
  GLint filter_direction_location = -1;
  GLint packed_video_location = -1;
  GLint rgb_input_location = -1;
  std::array<GLuint, 2> scale_framebuffers{};
  std::array<GLuint, 2> scale_textures{};
  std::array<std::pair<int, int>, 2> scale_sizes{};
  uint64_t scaled_sequence = 0;
  bool scaling_available = false;
  bool scale_verified = false;
  GLenum framebuffer_target = GL_FRAMEBUFFER;
  GLenum framebuffer_binding = GL_FRAMEBUFFER_BINDING;
  std::array<int, 4> logged_render_size{};
  int texture_width = 0;
  int texture_height = 0;
  int cpu_texture_width = 0;
  int cpu_texture_height = 0;
  bool pixel_unpack_buffer_available = false;
  bool unpack_subimage_available = false;
  bool cpu_upload_verified = false;
  bool draw_verified = false;
  std::vector<unsigned char> cpu_fallback;
  std::string uploaded_stream;
  uint64_t uploaded_sequence = 0;
  VideoLatencyFrame uploaded_timing;
  bool uploaded_rgb_input = false;
#if defined(_WIN32)
  struct D3D11TextureEntry {
    IUnknown *d3d_texture = nullptr;
    GLuint gl_texture = 0;
    HANDLE dx_object = nullptr;
    int width = 0;
    int height = 0;
    bool configured = false;
    uint64_t last_used = 0;
  };

  bool swap_interval_zero_wanted = false;
  int last_swap_interval_width = 0;
  int last_swap_interval_height = 0;
  bool d3d11_interop_available = false;
  bool d3d11_interop_disabled = false;
  bool d3d11_native_logged = false;
  bool d3d11_fallback_logged = false;
  IUnknown *d3d11_bound_device = nullptr;
  HANDLE d3d11_dx_device = nullptr;
  std::array<D3D11TextureEntry, kMaxD3D11InteropTextures> d3d11_entries{};
  uint64_t d3d11_use_counter = 0;
  NativeVideoFrameRef displayed_d3d11_frame;
  size_t displayed_d3d11_entry = kMaxD3D11InteropTextures;

  void ReleaseD3D11Entry(D3D11TextureEntry &entry) {
    if (entry.dx_object && d3d11_dx_device && gl.wgl_dx_unregister_object) {
      gl.wgl_dx_unregister_object(d3d11_dx_device, entry.dx_object);
    }
    if (entry.gl_texture != 0) {
      glDeleteTextures(1, &entry.gl_texture);
    }
    if (entry.d3d_texture) {
      entry.d3d_texture->Release();
    }
    entry = {};
  }

  void ReleaseD3D11Interop() {
    if (d3d11_dx_device) {
      glFinish();
    }
    for (auto &entry : d3d11_entries) {
      ReleaseD3D11Entry(entry);
    }
    if (d3d11_dx_device && gl.wgl_dx_close_device) {
      gl.wgl_dx_close_device(d3d11_dx_device);
    }
    d3d11_dx_device = nullptr;
    displayed_d3d11_frame.Reset();
    displayed_d3d11_entry = kMaxD3D11InteropTextures;
    uploaded_rgb_input = false;
    if (d3d11_bound_device) {
      d3d11_bound_device->Release();
      d3d11_bound_device = nullptr;
    }
  }

  bool PrepareD3D11Frame(const NativeVideoFrameRef &native_frame,
                         size_t *out_entry_index) {
    const MiniRtcNativeVideoFrame *frame = native_frame.Get();
    if (!out_entry_index || !d3d11_interop_available ||
        d3d11_interop_disabled || !frame ||
        frame->type != MiniRtcNativeVideoFrameD3D11Bgra ||
        !frame->payload.d3d11_bgra.device ||
        !frame->payload.d3d11_bgra.texture) {
      return false;
    }
    auto *dev = static_cast<IUnknown *>(frame->payload.d3d11_bgra.device);
    auto *tex = static_cast<IUnknown *>(frame->payload.d3d11_bgra.texture);
    const int width = static_cast<int>(frame->width);
    const int height = static_cast<int>(frame->height);
    if (dev != d3d11_bound_device || !d3d11_dx_device) {
      ReleaseD3D11Interop();
      d3d11_dx_device = gl.wgl_dx_open_device(dev);
      if (!d3d11_dx_device) {
        d3d11_interop_disabled = true;
        return false;
      }
      dev->AddRef();
      d3d11_bound_device = dev;
    }
    for (size_t i = 0; i < d3d11_entries.size(); ++i) {
      auto &entry = d3d11_entries[i];
      if (entry.d3d_texture == tex && entry.dx_object != nullptr) {
        if (entry.width == width && entry.height == height) {
          entry.last_used = ++d3d11_use_counter;
          *out_entry_index = i;
          return true;
        }
        glFinish();
        ReleaseD3D11Entry(entry);
        if (displayed_d3d11_entry == i) {
          displayed_d3d11_entry = kMaxD3D11InteropTextures;
        }
        break;
      }
    }
    size_t target = kMaxD3D11InteropTextures;
    uint64_t oldest_use = std::numeric_limits<uint64_t>::max();
    for (size_t i = 0; i < d3d11_entries.size(); ++i) {
      if (!d3d11_entries[i].dx_object) {
        target = i;
        break;
      }
      if (i != displayed_d3d11_entry &&
          d3d11_entries[i].last_used < oldest_use) {
        oldest_use = d3d11_entries[i].last_used;
        target = i;
      }
    }
    if (target == kMaxD3D11InteropTextures) {
      target = 0;
    }
    auto &entry = d3d11_entries[target];
    if (entry.dx_object) {
      glFinish();
      ReleaseD3D11Entry(entry);
      if (displayed_d3d11_entry == target) {
        displayed_d3d11_entry = kMaxD3D11InteropTextures;
      }
    }
    glGenTextures(1, &entry.gl_texture);
    if (entry.gl_texture == 0) {
      d3d11_interop_disabled = true;
      ReleaseD3D11Interop();
      return false;
    }
    entry.dx_object = gl.wgl_dx_register_object(
        d3d11_dx_device, tex, entry.gl_texture, GL_TEXTURE_2D,
        kWglAccessReadOnlyNv);
    if (!entry.dx_object) {
      glDeleteTextures(1, &entry.gl_texture);
      entry.gl_texture = 0;
      d3d11_interop_disabled = true;
      ReleaseD3D11Interop();
      return false;
    }
    tex->AddRef();
    entry.d3d_texture = tex;
    entry.width = width;
    entry.height = height;
    entry.configured = false;
    entry.last_used = ++d3d11_use_counter;
    *out_entry_index = target;
    return true;
  }
#endif

#if CROSSDESK_OPENGL_CUDA_INTEROP
  enum class CudaUploadResult {
    ready,
    busy,
    unavailable,
  };

  struct CudaUploadSlot {
    GLuint buffer = 0;
    GLuint y_texture = 0;
    GLuint uv_texture = 0;
    size_t capacity = 0;
    int texture_width = 0;
    int texture_height = 0;
    CudaOpenGlVideoBuffer *resource = nullptr;
    GLsync fence = nullptr;
  };

  std::array<CudaUploadSlot, kCudaUploadSlotCount> cuda_upload_slots;
  size_t next_cuda_upload_slot = 0;
  size_t displayed_cuda_upload_slot = kCudaUploadSlotCount;
  void *cuda_context = nullptr;
  bool cuda_interop_disabled = false;
  std::atomic<bool> cuda_cpu_fallback{false};
  bool cuda_native_logged = false;
  bool cuda_fallback_logged = false;
  uint64_t cuda_busy_drop_count = 0;

  void DisableCudaInterop() {
    cuda_interop_disabled = true;
    cuda_cpu_fallback.store(true, std::memory_order_release);
  }

  bool IsCudaSlotAvailable(CudaUploadSlot &slot) {
    if (!slot.fence) {
      return true;
    }
    const GLenum wait_result =
        gl.client_wait_sync(slot.fence, 0, 0);
    if (wait_result == GL_WAIT_FAILED) {
      LOG_WARN("CUDA/OpenGL glClientWaitSync failed, error={}", glGetError());
      DisableCudaInterop();
      return false;
    }
    if (wait_result != GL_ALREADY_SIGNALED &&
        wait_result != GL_CONDITION_SATISFIED) {
      return false;
    }
    gl.delete_sync(slot.fence);
    slot.fence = nullptr;
    return true;
  }

  void ReleaseCudaInterop() {
    bool has_gl_resources = false;
    for (const auto &slot : cuda_upload_slots) {
      has_gl_resources = has_gl_resources || slot.buffer != 0 || slot.fence;
    }
    if (has_gl_resources) {
      glFinish();
    }
    for (auto &slot : cuda_upload_slots) {
      if (slot.fence && gl.delete_sync) {
        gl.delete_sync(slot.fence);
        slot.fence = nullptr;
      }
    }

    cuda_context = nullptr;

    for (auto &slot : cuda_upload_slots) {
      DestroyCudaOpenGlVideoBuffer(slot.resource);
      if (slot.buffer != 0 && gl.delete_buffers) {
        gl.delete_buffers(1, &slot.buffer);
      }
      if (slot.y_texture != 0) {
        glDeleteTextures(1, &slot.y_texture);
      }
      if (slot.uv_texture != 0) {
        glDeleteTextures(1, &slot.uv_texture);
      }
      slot = {};
    }
    next_cuda_upload_slot = 0;
    displayed_cuda_upload_slot = kCudaUploadSlotCount;
  }

  bool PrepareCudaContext(const NativeVideoFrameRef &native_frame) {
    const MiniRtcNativeVideoFrame *frame = native_frame.Get();
    if (!frame || !frame->payload.cuda_nv12.context || cuda_interop_disabled) {
      DisableCudaInterop();
      return false;
    }

    void *frame_context = frame->payload.cuda_nv12.context;
    if (cuda_context && cuda_context != frame_context) {
      ReleaseCudaInterop();
    }
    cuda_context = frame_context;
    return true;
  }

  bool PrepareCudaSlot(CudaUploadSlot &slot, size_t required_size,
                       const MiniRtcNativeVideoFrame *frame) {
    if (slot.buffer == 0) {
      gl.gen_buffers(1, &slot.buffer);
    }
    if (slot.buffer == 0) {
      LOG_WARN("CUDA/OpenGL glGenBuffers failed, error={}", glGetError());
      return false;
    }

    if (slot.capacity < required_size) {
      DestroyCudaOpenGlVideoBuffer(slot.resource);
      slot.resource = nullptr;
      GLint previous_unpack_buffer = 0;
      glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &previous_unpack_buffer);
      gl.bind_buffer(GL_PIXEL_UNPACK_BUFFER, slot.buffer);
      gl.buffer_data(GL_PIXEL_UNPACK_BUFFER,
                     static_cast<GLsizeiptr>(required_size), nullptr,
                     GL_STREAM_DRAW);
      gl.bind_buffer(GL_PIXEL_UNPACK_BUFFER,
                     static_cast<GLuint>(previous_unpack_buffer));
      const GLenum buffer_error = glGetError();
      if (buffer_error != GL_NO_ERROR) {
        LOG_WARN("CUDA/OpenGL glBufferData failed, error={}", buffer_error);
        return false;
      }
      slot.capacity = required_size;
    }

    if (!slot.resource) {
      slot.resource = CreateCudaOpenGlVideoBuffer(frame, slot.buffer);
    }
    return slot.resource != nullptr;
  }

  bool PrepareCudaTextures(CudaUploadSlot &slot) {
    const bool needs_configuration =
        slot.y_texture == 0 || slot.uv_texture == 0;
    if (slot.y_texture == 0) {
      glGenTextures(1, &slot.y_texture);
    }
    if (slot.uv_texture == 0) {
      glGenTextures(1, &slot.uv_texture);
    }
    if (slot.y_texture == 0 || slot.uv_texture == 0) {
      return false;
    }
    if (!needs_configuration) {
      return true;
    }
    for (const auto [unit, texture] :
         {std::pair{GL_TEXTURE0, slot.y_texture},
          std::pair{GL_TEXTURE1, slot.uv_texture}}) {
      gl.active_texture(unit);
      glBindTexture(GL_TEXTURE_2D, texture);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    return glGetError() == GL_NO_ERROR;
  }

  CudaUploadResult CopyCudaFrameToUploadBuffer(
      const NativeVideoFrameRef &native_frame, size_t *upload_slot_index) {
    const MiniRtcNativeVideoFrame *frame = native_frame.Get();
    if (!upload_slot_index || !PrepareCudaContext(native_frame)) {
      return CudaUploadResult::unavailable;
    }

    size_t selected_index = kCudaUploadSlotCount;
    for (size_t offset = 0; offset < cuda_upload_slots.size(); ++offset) {
      const size_t index =
          (next_cuda_upload_slot + offset) % cuda_upload_slots.size();
      if (IsCudaSlotAvailable(cuda_upload_slots[index])) {
        selected_index = index;
        break;
      }
      if (cuda_interop_disabled) {
        return CudaUploadResult::unavailable;
      }
    }
    if (selected_index == kCudaUploadSlotCount) {
      ++cuda_busy_drop_count;
      if (cuda_busy_drop_count == 1 || cuda_busy_drop_count % 300 == 0) {
        LOG_WARN("CUDA/OpenGL upload ring busy; dropped {} display frames",
                 cuda_busy_drop_count);
      }
      return CudaUploadResult::busy;
    }

    CudaUploadSlot &slot = cuda_upload_slots[selected_index];
    const size_t packed_size =
        static_cast<size_t>(frame->width) * frame->height * 3U / 2U;
    if (!PrepareCudaSlot(slot, packed_size, frame) ||
        UploadCudaFrameToOpenGlBuffer(slot.resource, frame) != 0) {
      DisableCudaInterop();
      return CudaUploadResult::unavailable;
    }

    *upload_slot_index = selected_index;
    next_cuda_upload_slot = (selected_index + 1) % cuda_upload_slots.size();
    return CudaUploadResult::ready;
  }
#endif

  // The vertex buffer and program are shared with the final underlay draw.
  void DrawVideo(GLuint y, GLuint uv, int source_width, int source_height,
                 int target_width, int target_height, int video_x, int video_y,
                 int video_width, int video_height, int corner_radius,
                 bool enabled, bool packed, float filter_x = 0.0f,
                 float filter_y = 0.0f, bool rgb_input = false) {
    gl.active_texture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, y);
    gl.active_texture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, uv);
    gl.uniform_2f(source_size_location, static_cast<GLfloat>(source_width),
                  static_cast<GLfloat>(source_height));
    gl.uniform_2f(target_size_location, static_cast<GLfloat>(target_width),
                  static_cast<GLfloat>(target_height));
    gl.uniform_4f(video_rect_location, static_cast<GLfloat>(video_x),
                  static_cast<GLfloat>(video_y),
                  static_cast<GLfloat>(video_width),
                  static_cast<GLfloat>(video_height));
    gl.uniform_1f(corner_radius_location, static_cast<GLfloat>(corner_radius));
    gl.uniform_1f(video_enabled_location, enabled ? 1.0f : 0.0f);
    gl.uniform_1f(packed_video_location, packed ? 1.0f : 0.0f);
    gl.uniform_1f(rgb_input_location, rgb_input ? 1.0f : 0.0f);
    gl.uniform_2f(filter_direction_location, filter_x, filter_y);
    glViewport(0, 0, target_width, target_height);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  }

  bool PrepareScaleTarget(size_t index, int width, int height) {
    gl.bind_framebuffer(framebuffer_target, scale_framebuffers[index]);
    const bool resized = scale_sizes[index] != std::pair{width, height};
    if (!resized && scale_verified) {
      return true;
    }
    if (resized) {
      scale_verified = false;
      while (glGetError() != GL_NO_ERROR) {
      }
      gl.active_texture(GL_TEXTURE0);
      glBindTexture(GL_TEXTURE_2D, scale_textures[index]);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA,
                   GL_UNSIGNED_BYTE, nullptr);
      gl.framebuffer_texture_2d(framebuffer_target, GL_COLOR_ATTACHMENT0,
                                GL_TEXTURE_2D, scale_textures[index], 0);
      scale_sizes[index] = {width, height};
    }
    return gl.check_framebuffer_status(framebuffer_target) ==
               GL_FRAMEBUFFER_COMPLETE &&
           glGetError() == GL_NO_ERROR;
  }

  bool ScaleVideo(GLuint y, GLuint uv, int width, int height, int output_width,
                  int output_height, bool rgb_input = false) {
    if (!scaling_available) {
      return false;
    }
    if (scaled_sequence == uploaded_sequence &&
        scale_sizes[1] == std::pair{output_width, output_height}) {
      return true;
    }

    GLint previous_framebuffer = 0;
    glGetIntegerv(framebuffer_binding, &previous_framebuffer);
    if (scale_framebuffers[0] == 0) {
      gl.gen_framebuffers(static_cast<GLsizei>(scale_framebuffers.size()),
                          scale_framebuffers.data());
      glGenTextures(static_cast<GLsizei>(scale_textures.size()),
                      scale_textures.data());
      gl.active_texture(GL_TEXTURE0);
      for (const GLuint texture : scale_textures) {
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      }
      scale_verified = false;
    }
    // A CUDA upload may have left its PBO bound: nullptr below allocates empty
    // render targets and must never be interpreted as a PBO byte offset.
    if (pixel_unpack_buffer_available) {
      gl.bind_buffer(GL_PIXEL_UNPACK_BUFFER, 0);
    }
    bool success = scale_framebuffers[0] != 0 && scale_framebuffers[1] != 0 &&
                   scale_textures[0] != 0 && scale_textures[1] != 0;
    bool packed = false;
    while (success && (width != output_width || height != output_height)) {
      // Bound shader work without truncating the filter for very small windows.
      const int next_width = std::max(output_width, (width + 3) / 4);
      const int next_height = std::max(output_height, (height + 3) / 4);
      if (!PrepareScaleTarget(0, next_width, height)) {
        success = false;
        break;
      }
      DrawVideo(y, uv, width, height, next_width, height, 0, 0, next_width,
                height, 0, true, packed, 1.0f, 0.0f, rgb_input);
      if (!PrepareScaleTarget(1, next_width, next_height)) {
        success = false;
        break;
      }
      DrawVideo(scale_textures[0], uv, next_width, height, next_width,
                next_height, 0, 0, next_width, next_height, 0, true, true,
                0.0f, 1.0f, rgb_input);
      if (!scale_verified) {
        success = glGetError() == GL_NO_ERROR;
      }
      y = scale_textures[1];
      width = next_width;
      height = next_height;
      packed = true;
    }
    gl.bind_framebuffer(framebuffer_target,
                         static_cast<GLuint>(previous_framebuffer));
    if (!success) {
      scaling_available = false;
      scale_verified = false;
      while (glGetError() != GL_NO_ERROR) {
      }
      LOG_WARN("OpenGL video downsampling unavailable; using linear sampling");
      return false;
    }
    scale_verified = true;
    scaled_sequence = uploaded_sequence;
    return true;
  }

  void ResetGlHandles() {
    program = 0;
    vertex_buffer = 0;
    vertex_array = 0;
    modern_gl = false;
    y_texture = 0;
    uv_texture = 0;
    position_location = -1;
    texcoord_location = -1;
    y_texture_location = -1;
    uv_texture_location = -1;
    target_size_location = -1;
    video_rect_location = -1;
    corner_radius_location = -1;
    video_enabled_location = -1;
    source_size_location = -1;
    filter_direction_location = -1;
    packed_video_location = -1;
    rgb_input_location = -1;
    uploaded_rgb_input = false;
#if defined(_WIN32)
    last_swap_interval_width = 0;
    last_swap_interval_height = 0;
    displayed_d3d11_entry = kMaxD3D11InteropTextures;
#endif
    scale_framebuffers = {};
    scale_textures = {};
    scale_sizes = {};
    scaled_sequence = 0;
    scaling_available = false;
    scale_verified = false;
    logged_render_size = {};
    texture_width = 0;
    texture_height = 0;
    cpu_texture_width = 0;
    cpu_texture_height = 0;
    cpu_upload_verified = false;
    draw_verified = false;
    uploaded_stream.clear();
    uploaded_sequence = 0;
    uploaded_timing = {};
#if CROSSDESK_OPENGL_CUDA_INTEROP
    displayed_cuda_upload_slot = kCudaUploadSlotCount;
#endif
  }
};

OpenGlVideoRenderer::OpenGlVideoRenderer()
    : impl_(std::make_unique<Impl>()) {}

OpenGlVideoRenderer::~OpenGlVideoRenderer() = default;

bool OpenGlVideoRenderer::Setup() {
  if (IsReady()) {
    return true;
  }
  impl_->ready.store(false, std::memory_order_release);
  impl_->ResetGlHandles();
  if (!impl_->gl.Load()) {
    LOG_WARN("OpenGL NV12 underlay unavailable: required functions missing");
    return false;
  }
  const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
  const bool is_gles = version && std::strstr(version, "OpenGL ES") != nullptr;
  int major = 0;
  int minor = 0;
  if (version) {
    std::sscanf(is_gles ? version + std::strlen("OpenGL ES ") : version,
                "%d.%d", &major, &minor);
  }
  // Slint may fall back from GLES to a desktop core context. In that context
  // VAO 0, legacy luminance textures and legacy shader inputs are not usable.
  impl_->modern_gl = major >= 3;
  if (impl_->modern_gl && !impl_->gl.LoadVertexArrayFunctions()) {
    LOG_WARN("OpenGL NV12 underlay unavailable: vertex array functions missing");
    return false;
  }
  const auto *extensions = major < 3
      ? reinterpret_cast<const char *>(glGetString(GL_EXTENSIONS)) : nullptr;
  impl_->pixel_unpack_buffer_available = major >= 3 ||
      (!is_gles && ((major == 2 && minor >= 1) ||
                    HasOpenGlExtension(extensions, "GL_ARB_pixel_buffer_object")));
  impl_->unpack_subimage_available = !is_gles || major >= 3 ||
      HasOpenGlExtension(extensions, "GL_EXT_unpack_subimage");
  impl_->scaling_available = impl_->gl.LoadFramebufferFunctions();
  impl_->framebuffer_target = major >= 3 ? GL_DRAW_FRAMEBUFFER : GL_FRAMEBUFFER;
  impl_->framebuffer_binding =
      major >= 3 ? GL_DRAW_FRAMEBUFFER_BINDING : GL_FRAMEBUFFER_BINDING;
#if CROSSDESK_OPENGL_CUDA_INTEROP
  // GLX may return entry points even if the current GLES 2 context cannot
  // use them. Gate CUDA interop on context capabilities as well as symbols.
  const bool sync_available = is_gles ? major >= 3
      : major > 3 || (major == 3 && minor >= 2) ||
            HasOpenGlExtension(extensions, "GL_ARB_sync");
  impl_->cuda_interop_disabled = !impl_->pixel_unpack_buffer_available ||
      !sync_available || !impl_->gl.LoadSyncFunctions();
  impl_->cuda_cpu_fallback.store(impl_->cuda_interop_disabled,
                                std::memory_order_release);
  impl_->cuda_native_logged = false;
  impl_->cuda_fallback_logged = false;
  impl_->cuda_busy_drop_count = 0;
  if (impl_->cuda_interop_disabled) {
    LOG_WARN("CUDA/OpenGL sync functions unavailable; using CPU fallback");
  }
#endif
#if defined(_WIN32)
  impl_->d3d11_interop_available =
      impl_->gl.LoadWindowsExtensions() &&
      !EnvFlagDisabled("FARLINK_OPENGL_D3D11_INTEROP");
  impl_->d3d11_interop_disabled = !impl_->d3d11_interop_available;
  impl_->d3d11_native_logged = false;
  impl_->d3d11_fallback_logged = false;
  // Windowed OpenGL on Windows is always composited by DWM (tear-free).
  // Disabling VSync swap blocking avoids stalling the UI thread for up to one
  // display interval per frame; FARLINK_OPENGL_VSYNC=1 restores VSync for A/B.
  impl_->swap_interval_zero_wanted = !EnvFlagEnabled("FARLINK_OPENGL_VSYNC");
  if (impl_->swap_interval_zero_wanted && impl_->gl.wgl_swap_interval) {
    const BOOL applied = impl_->gl.wgl_swap_interval(0);
    LOG_INFO("OpenGL swap interval set to 0 (immediate DWM present, ok={})",
             applied ? "true" : "false");
  }
#endif

  const std::string shader_version = is_gles
      ? (impl_->modern_gl ? "#version 300 es\n" : "#version 100\n")
      : (major > 3 || (major == 3 && minor >= 2) ? "#version 150\n"
         : impl_->modern_gl ? "#version 130\n" : "#version 110\n");
  const std::string vertex_source = shader_version +
      (impl_->modern_gl ? "#define INPUT in\n#define OUTPUT out\n"
                        : "#define INPUT attribute\n#define OUTPUT varying\n") + R"glsl(
INPUT vec2 position;
INPUT vec2 texcoord;
OUTPUT vec2 video_texcoord;
void main() {
  video_texcoord = texcoord;
  gl_Position = vec4(position, 0.0, 1.0);
}
)glsl";
  const std::string fragment_source = shader_version +
      (is_gles ? "#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
                 "precision highp float;\n"
                 "#else\nprecision mediump float;\n#endif\n" : "") +
      (impl_->modern_gl
           ? "#define INPUT in\n#define SAMPLE texture\n"
             "#define UV_CHANNELS rg\nout vec4 fragment_color;\n"
           : "#define INPUT varying\n#define SAMPLE texture2D\n"
             "#define UV_CHANNELS ra\n#define fragment_color gl_FragColor\n") + R"glsl(
uniform sampler2D y_texture;
uniform sampler2D uv_texture;
uniform vec2 target_size;
uniform vec2 source_size;
uniform vec2 filter_direction;
uniform float packed_video;
uniform float rgb_input;
uniform vec4 video_rect;
uniform float corner_radius;
uniform float video_enabled;
INPUT vec2 video_texcoord;
// A separable Lanczos-2 low-pass filter. Each pass reduces by at most 4x,
// so 16 taps cover its complete support even for non-integer scale ratios.
float lanczos2(float x) {
  x = abs(x);
  if (x < 0.0001) return 1.0;
  if (x >= 2.0) return 0.0;
  float p = 3.14159265359 * x;
  return sin(p) * sin(p * 0.5) / (p * p * 0.5);
}
vec4 sample_plane(sampler2D plane, vec2 size, vec2 coord) {
  // FBO textures have the opposite vertical origin to the decoded NV12 planes.
  if (packed_video > 0.5) coord.y = 1.0 - coord.y;
  if (filter_direction.x + filter_direction.y < 0.5)
    return SAMPLE(plane, coord);
  float scale = max(1.0, dot(size / video_rect.zw, filter_direction));
  float center = dot(coord * size - vec2(0.5), filter_direction);
  float first = floor(center - 2.0 * scale) + 1.0;
  vec4 sum = vec4(0.0);
  float weight_sum = 0.0;
  for (int tap = 0; tap < 16; ++tap) {
    float offset = first + float(tap) - center;
    if (offset >= 2.0 * scale) break;
    float weight = lanczos2(offset / scale);
    sum += weight * SAMPLE(plane, coord + filter_direction * offset / size);
    weight_sum += weight;
  }
  return sum / weight_sum;
}
vec3 sample_video(vec2 coord) {
  vec4 y_sample = sample_plane(y_texture, source_size, coord);
  if (packed_video > 0.5 || rgb_input > 0.5) return y_sample.rgb;
  return vec3(y_sample.r,
              sample_plane(uv_texture, source_size * 0.5, coord).UV_CHANNELS);
}
void main() {
  vec2 surface_point = video_texcoord * target_size;
  vec3 rgb = vec3(0.0);
  if (video_enabled > 0.5 &&
      surface_point.x >= video_rect.x &&
      surface_point.x <= video_rect.x + video_rect.z &&
      surface_point.y >= video_rect.y &&
      surface_point.y <= video_rect.y + video_rect.w) {
    vec2 frame_texcoord =
        (surface_point - video_rect.xy) / video_rect.zw;
    vec3 sample_val = sample_video(frame_texcoord);
    if (filter_direction.x + filter_direction.y > 0.5) {
      // Intermediate RGBA textures carry Y/U/V (or R/G/B) until the final pass.
      fragment_color = vec4(sample_val, 1.0);
      return;
    }
    if (rgb_input > 0.5) {
      rgb = sample_val;
    } else {
      float y = 1.16438356 * (sample_val.x - 16.0 / 255.0);
      vec2 uv = sample_val.yz - vec2(128.0 / 255.0);
      rgb = clamp(vec3(y + 1.59602678 * uv.y,
                       y - 0.39176229 * uv.x - 0.81296764 * uv.y,
                       y + 2.01723214 * uv.x),
                  0.0, 1.0);
    }
  }
  float coverage = 1.0;
  if (corner_radius > 0.0) {
    vec2 half_size = target_size * 0.5;
    vec2 corner = abs(surface_point - half_size) -
                  (half_size - vec2(corner_radius));
    float distance_to_edge =
        length(max(corner, vec2(0.0))) +
        min(max(corner.x, corner.y), 0.0) - corner_radius;
    coverage = clamp(0.5 - distance_to_edge, 0.0, 1.0);
  }
  fragment_color = vec4(rgb * coverage, coverage);
}
)glsl";

  const GLuint vertex_shader =
      CompileShader(impl_->gl, GL_VERTEX_SHADER, vertex_source.c_str());
  const GLuint fragment_shader =
      CompileShader(impl_->gl, GL_FRAGMENT_SHADER, fragment_source.c_str());
  if (vertex_shader == 0 || fragment_shader == 0) {
    if (vertex_shader != 0)
      impl_->gl.delete_shader(vertex_shader);
    if (fragment_shader != 0)
      impl_->gl.delete_shader(fragment_shader);
    return false;
  }

  impl_->program = impl_->gl.create_program();
  impl_->gl.attach_shader(impl_->program, vertex_shader);
  impl_->gl.attach_shader(impl_->program, fragment_shader);
  impl_->gl.link_program(impl_->program);
  impl_->gl.delete_shader(vertex_shader);
  impl_->gl.delete_shader(fragment_shader);

  GLint linked = GL_FALSE;
  impl_->gl.get_program_iv(impl_->program, GL_LINK_STATUS, &linked);
  if (linked != GL_TRUE) {
    GLint log_length = 0;
    impl_->gl.get_program_iv(impl_->program, GL_INFO_LOG_LENGTH, &log_length);
    std::string log(static_cast<size_t>(std::max(log_length, 1)), '\0');
    GLsizei written = 0;
    impl_->gl.get_program_info_log(
        impl_->program, static_cast<GLsizei>(log.size()), &written, log.data());
    if (written >= 0 && static_cast<size_t>(written) < log.size()) {
      log.resize(static_cast<size_t>(written));
    }
    LOG_ERROR("OpenGL NV12 program link failed: {}", log);
    impl_->gl.delete_program(impl_->program);
    impl_->ResetGlHandles();
    return false;
  }

  impl_->position_location =
      impl_->gl.get_attrib_location(impl_->program, "position");
  impl_->texcoord_location =
      impl_->gl.get_attrib_location(impl_->program, "texcoord");
  impl_->y_texture_location =
      impl_->gl.get_uniform_location(impl_->program, "y_texture");
  impl_->uv_texture_location =
      impl_->gl.get_uniform_location(impl_->program, "uv_texture");
  impl_->target_size_location =
      impl_->gl.get_uniform_location(impl_->program, "target_size");
  impl_->video_rect_location =
      impl_->gl.get_uniform_location(impl_->program, "video_rect");
  impl_->corner_radius_location =
      impl_->gl.get_uniform_location(impl_->program, "corner_radius");
  impl_->video_enabled_location =
      impl_->gl.get_uniform_location(impl_->program, "video_enabled");
  impl_->source_size_location =
      impl_->gl.get_uniform_location(impl_->program, "source_size");
  impl_->filter_direction_location =
      impl_->gl.get_uniform_location(impl_->program, "filter_direction");
  impl_->packed_video_location =
      impl_->gl.get_uniform_location(impl_->program, "packed_video");
  impl_->rgb_input_location =
      impl_->gl.get_uniform_location(impl_->program, "rgb_input");
  if (impl_->position_location < 0 || impl_->texcoord_location < 0 ||
      impl_->y_texture_location < 0 || impl_->uv_texture_location < 0 ||
      impl_->target_size_location < 0 || impl_->video_rect_location < 0 ||
      impl_->corner_radius_location < 0 ||
      impl_->video_enabled_location < 0 || impl_->source_size_location < 0 ||
      impl_->filter_direction_location < 0 || impl_->packed_video_location < 0 ||
      impl_->rgb_input_location < 0) {
    LOG_ERROR("OpenGL NV12 program is missing required shader bindings");
    impl_->gl.delete_program(impl_->program);
    impl_->ResetGlHandles();
    return false;
  }

  static constexpr GLfloat kVertices[] = {
      -1.0f, 1.0f,  0.0f, 0.0f, // top-left
      -1.0f, -1.0f, 0.0f, 1.0f, // bottom-left
      1.0f,  1.0f,  1.0f, 0.0f, // top-right
      1.0f,  -1.0f, 1.0f, 1.0f, // bottom-right
  };
  GLint previous_array_buffer = 0;
  glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &previous_array_buffer);
  while (glGetError() != GL_NO_ERROR) {
  }
  if (impl_->modern_gl) {
    impl_->gl.gen_vertex_arrays(1, &impl_->vertex_array);
  }
  impl_->gl.gen_buffers(1, &impl_->vertex_buffer);
  impl_->gl.bind_buffer(GL_ARRAY_BUFFER, impl_->vertex_buffer);
  impl_->gl.buffer_data(GL_ARRAY_BUFFER, sizeof(kVertices), kVertices,
                        GL_STATIC_DRAW);
  impl_->gl.bind_buffer(GL_ARRAY_BUFFER,
                        static_cast<GLuint>(previous_array_buffer));

  GLint previous_active_texture = GL_TEXTURE0;
  glGetIntegerv(GL_ACTIVE_TEXTURE, &previous_active_texture);
  impl_->gl.active_texture(GL_TEXTURE0);
  GLint previous_texture_0 = 0;
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_texture_0);
  impl_->gl.active_texture(GL_TEXTURE1);
  GLint previous_texture_1 = 0;
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_texture_1);
  glGenTextures(1, &impl_->y_texture);
  glGenTextures(1, &impl_->uv_texture);
  for (const auto [unit, texture] :
       {std::pair{GL_TEXTURE0, impl_->y_texture},
        std::pair{GL_TEXTURE1, impl_->uv_texture}}) {
    impl_->gl.active_texture(unit);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  }
  impl_->gl.active_texture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous_texture_0));
  impl_->gl.active_texture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous_texture_1));
  impl_->gl.active_texture(static_cast<GLenum>(previous_active_texture));

  const GLenum setup_error = glGetError();
  if (impl_->program == 0 || impl_->vertex_buffer == 0 ||
      (impl_->modern_gl && impl_->vertex_array == 0) ||
      impl_->y_texture == 0 || impl_->uv_texture == 0 ||
      setup_error != GL_NO_ERROR) {
    LOG_ERROR("OpenGL NV12 resource setup failed, error={}", setup_error);
    Teardown();
    return false;
  }

  impl_->ready.store(true, std::memory_order_release);
  const auto *vendor = reinterpret_cast<const char *>(glGetString(GL_VENDOR));
  const auto *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
  GLint profile = 0;
  if (!is_gles && (major > 3 || (major == 3 && minor >= 2))) {
    glGetIntegerv(GL_CONTEXT_PROFILE_MASK, &profile);
  }
  LOG_INFO("OpenGL NV12 underlay initialized ({}), vendor={}, renderer={}, "
           "profile={}, textures={}, vao={}",
           version ? version : "unknown OpenGL version",
           vendor ? vendor : "unknown", renderer ? renderer : "unknown",
           profile, impl_->modern_gl ? "R/RG" : "luminance",
           impl_->vertex_array);
  return true;
}

void OpenGlVideoRenderer::Teardown() {
  impl_->ready.store(false, std::memory_order_release);
  {
    std::lock_guard lock(impl_->frames->mutex);
    for (auto &slot : impl_->frames->slots) {
      slot.native_frame.Reset();
      slot.timing = {};
      slot.valid = false;
      slot.use = SlotUse::available;
    }
    impl_->frames->latest_native_frame.Reset();
    impl_->frames->latest_native_stream.clear();
    impl_->frames->latest_native_width = 0;
    impl_->frames->latest_native_height = 0;
    impl_->frames->latest_native_sequence = 0;
  }
  if (impl_->scale_framebuffers[0] != 0 || impl_->scale_framebuffers[1] != 0) {
    impl_->gl.delete_framebuffers(
        static_cast<GLsizei>(impl_->scale_framebuffers.size()),
        impl_->scale_framebuffers.data());
  }
  glDeleteTextures(static_cast<GLsizei>(impl_->scale_textures.size()),
                    impl_->scale_textures.data());
#if CROSSDESK_OPENGL_CUDA_INTEROP
  impl_->ReleaseCudaInterop();
#endif
#if defined(_WIN32)
  impl_->ReleaseD3D11Interop();
#endif
  if (impl_->y_texture != 0)
    glDeleteTextures(1, &impl_->y_texture);
  if (impl_->uv_texture != 0)
    glDeleteTextures(1, &impl_->uv_texture);
  if (impl_->vertex_buffer != 0 && impl_->gl.delete_buffers) {
    impl_->gl.delete_buffers(1, &impl_->vertex_buffer);
  }
  if (impl_->vertex_array != 0 && impl_->gl.delete_vertex_arrays) {
    impl_->gl.delete_vertex_arrays(1, &impl_->vertex_array);
  }
  if (impl_->program != 0 && impl_->gl.delete_program) {
    impl_->gl.delete_program(impl_->program);
  }
  impl_->ResetGlHandles();
}

bool OpenGlVideoRenderer::IsReady() const {
  return impl_->ready.load(std::memory_order_acquire);
}

bool OpenGlVideoRenderer::IsActive() const { return IsReady(); }

bool OpenGlVideoRenderer::SetSelectedStream(std::string remote_id) {
  std::lock_guard lock(impl_->frames->mutex);
  if (impl_->frames->selected_stream == remote_id) {
    return false;
  }
  impl_->frames->selected_stream = std::move(remote_id);
  for (auto &slot : impl_->frames->slots) {
    if (slot.use == SlotUse::pending &&
        slot.remote_id != impl_->frames->selected_stream) {
      slot.use = SlotUse::available;
      slot.valid = false;
      slot.native_frame.Reset();
      slot.timing = {};
    }
  }
  return true;
}

void OpenGlVideoRenderer::DiscardStream(std::string_view remote_id) {
  std::lock_guard lock(impl_->frames->mutex);
  for (auto &slot : impl_->frames->slots) {
    if (slot.remote_id == remote_id && slot.use != SlotUse::uploading) {
      slot.valid = false;
      slot.use = SlotUse::available;
      slot.remote_id.clear();
      slot.native_frame.Reset();
      slot.timing = {};
    }
  }
  if (impl_->frames->selected_stream == remote_id) {
    impl_->frames->selected_stream.clear();
  }
  if (impl_->frames->latest_native_stream == remote_id) {
    impl_->frames->latest_native_frame.Reset();
    impl_->frames->latest_native_stream.clear();
    impl_->frames->latest_native_width = 0;
    impl_->frames->latest_native_height = 0;
    impl_->frames->latest_native_sequence = 0;
  }
}

OpenGlVideoRenderer::SubmitResult OpenGlVideoRenderer::SubmitNv12(
    std::string_view remote_id, const uint8_t *data, size_t size, int width,
    int height, VideoLatencyFrame timing) {
  return SubmitNv12Internal(remote_id, data, size, width, height, true, timing);
}

OpenGlVideoRenderer::SubmitResult OpenGlVideoRenderer::SubmitCachedNv12(
    std::string_view remote_id, const uint8_t *data, size_t size, int width,
    int height, VideoLatencyFrame timing) {
  return SubmitNv12Internal(remote_id, data, size, width, height, false,
                            timing);
}

OpenGlVideoRenderer::SubmitResult OpenGlVideoRenderer::SubmitNv12Internal(
    std::string_view remote_id, const uint8_t *data, size_t size, int width,
    int height, bool replace_pending, VideoLatencyFrame timing) {
  if (!IsReady()) {
    return SubmitResult::failed;
  }
  if (data == nullptr || width <= 0 || height <= 0 || (width & 1) != 0 ||
      (height & 1) != 0) {
    return SubmitResult::failed;
  }
  const size_t y_size = static_cast<size_t>(width) * height;
  const size_t required_size = y_size + y_size / 2;
  if (size < required_size) {
    return SubmitResult::failed;
  }

  auto &frames = *impl_->frames;
  VideoLatencyFrame replaced_timing;
  SubmitResult result = SubmitResult::submitted;
  {
    std::lock_guard lock(frames.mutex);
    if (!IsReady()) {
      return SubmitResult::failed;
    }
    if (frames.selected_stream != remote_id) {
      return SubmitResult::not_selected;
    }

    FrameSlot *target = nullptr;
    if (replace_pending) {
      for (auto &slot : frames.slots) {
        if (slot.use == SlotUse::pending) {
          target = &slot;
          break;
        }
      }
    } else {
      for (const auto &slot : frames.slots) {
        if (slot.valid && slot.remote_id == remote_id &&
            (slot.use == SlotUse::pending || slot.use == SlotUse::uploading)) {
          return SubmitResult::dropped;
        }
      }
    }
    if (target == nullptr) {
      uint64_t oldest_sequence = std::numeric_limits<uint64_t>::max();
      for (auto &slot : frames.slots) {
        if (slot.use != SlotUse::available) {
          continue;
        }
        if (!slot.valid) {
          target = &slot;
          break;
        }
        if (slot.sequence < oldest_sequence) {
          oldest_sequence = slot.sequence;
          target = &slot;
        }
      }
    }
    if (target == nullptr) {
      result = SubmitResult::dropped;
    } else {
      if (target->use == SlotUse::pending) {
        replaced_timing = std::move(target->timing);
      }
      target->bytes.resize(required_size);
      std::memcpy(target->bytes.data(), data, required_size);
      target->native_frame.Reset();
      target->width = width;
      target->height = height;
      target->remote_id.assign(remote_id);
      target->sequence = frames.next_sequence++;
      target->timing = timing;
      target->use = SlotUse::pending;
      target->valid = true;
    }
  }
  const auto now = VideoLatencyFrame::Clock::now();
  if (result == SubmitResult::dropped) {
    RecordBusyStage(timing, now);
    return result;
  }
  RecordReplacedStage(replaced_timing, now);
  RecordAcceptedStage(timing, now);
  return result;
}

OpenGlVideoRenderer::SubmitResult OpenGlVideoRenderer::SubmitNativeFrame(
    std::string_view remote_id, const MiniRtcNativeVideoFrame &frame,
    VideoLatencyFrame timing) {
  if (!IsReady()) {
    return SubmitResult::failed;
  }
  const MiniRtcNativeVideoFrame *native = GetOpenGlNativeFrame(frame);
  if (!native) {
    return SubmitResult::failed;
  }

  auto &frames = *impl_->frames;
  VideoLatencyFrame replaced_timing;
  SubmitResult result = SubmitResult::submitted;
  {
    std::lock_guard lock(frames.mutex);
    if (!IsReady()) {
      return SubmitResult::failed;
    }
    if (frames.selected_stream != remote_id) {
      return SubmitResult::not_selected;
    }

    // Latest-frame-only queue: replacing an unconsumed decoded frame bounds
    // latency without dropping compressed delta frames before decode.
    FrameSlot *target = nullptr;
    for (auto &slot : frames.slots) {
      if (slot.use == SlotUse::pending) {
        target = &slot;
        break;
      }
    }
    if (!target) {
      uint64_t oldest_sequence = std::numeric_limits<uint64_t>::max();
      for (auto &slot : frames.slots) {
        if (slot.use != SlotUse::available) {
          continue;
        }
        if (!slot.valid) {
          target = &slot;
          break;
        }
        if (slot.sequence < oldest_sequence) {
          oldest_sequence = slot.sequence;
          target = &slot;
        }
      }
    }
    if (!target) {
      result = SubmitResult::dropped;
    } else {
      if (target->use == SlotUse::pending) {
        replaced_timing = std::move(target->timing);
        target->timing = {};
      }
#if CROSSDESK_OPENGL_CUDA_INTEROP
      if (native->type == MiniRtcNativeVideoFrameCudaNv12 &&
          impl_->cuda_cpu_fallback.load(std::memory_order_acquire)) {
        const size_t required_size =
            static_cast<size_t>(native->width) * native->height * 3U / 2U;
        target->bytes.resize(required_size);
        if (native->copy_to_nv12(native->owner, target->bytes.data(),
                                 target->bytes.size()) != 0) {
          target->bytes.clear();
          target->native_frame.Reset();
          target->timing = {};
          target->valid = false;
          target->use = SlotUse::available;
          result = SubmitResult::failed;
        } else {
          target->native_frame.Reset();
        }
      } else
#endif
      {
        target->bytes.clear();
        target->native_frame = NativeVideoFrameRef(native);
      }
      if (result == SubmitResult::submitted) {
        target->width = static_cast<int>(native->width);
        target->height = static_cast<int>(native->height);
        target->remote_id.assign(remote_id);
        target->sequence = frames.next_sequence++;
        target->timing = timing;
        target->use = SlotUse::pending;
        target->valid = true;
      }
    }
  }
  const auto now = VideoLatencyFrame::Clock::now();
  RecordReplacedStage(replaced_timing, now);
  if (result == SubmitResult::dropped) {
    RecordBusyStage(timing, now);
  } else if (result == SubmitResult::submitted) {
    RecordAcceptedStage(timing, now);
  }
  return result;
}

uint64_t OpenGlVideoRenderer::PendingFrameSequence(
    std::string_view remote_id) const {
  std::lock_guard lock(impl_->frames->mutex);
  uint64_t newest = 0;
  for (const auto &slot : impl_->frames->slots) {
    if (slot.valid && slot.use == SlotUse::pending &&
        slot.remote_id == remote_id && slot.sequence > newest) {
      newest = slot.sequence;
    }
  }
  return newest;
}

OpenGlVideoRenderer::RenderOutcome
OpenGlVideoRenderer::RenderLatest(std::string_view remote_id,
                                  int target_width, int target_height,
                                  int top_inset_pixels,
                                  int corner_radius_pixels, float zoom, int pan_x, int pan_y) {
  if (!IsReady()) {
    return {RenderResult::failed};
  }
  if (target_width <= 0 || target_height <= 0) {
    return {RenderResult::idle};
  }

  size_t slot_index = kFrameSlotCount;
  uint64_t sequence = 0;
  int source_width = 0;
  int source_height = 0;
  const unsigned char *y_data = nullptr;
  const unsigned char *uv_data = nullptr;
  NativeVideoFrameRef active_native_frame;
  VideoLatencyFrame timing;
  std::array<VideoLatencyFrame, kFrameSlotCount> replaced_timings{};
  size_t replaced_count = 0;
  {
    std::lock_guard lock(impl_->frames->mutex);
    for (size_t index = 0; index < impl_->frames->slots.size(); ++index) {
      const auto &slot = impl_->frames->slots[index];
      if (slot.valid && slot.use == SlotUse::pending &&
          slot.remote_id == remote_id &&
          (slot_index == kFrameSlotCount || slot.sequence > sequence)) {
        slot_index = index;
        sequence = slot.sequence;
      }
    }
    if (slot_index != kFrameSlotCount) {
      auto &selected = impl_->frames->slots[slot_index];
      selected.use = SlotUse::uploading;
      source_width = selected.width;
      source_height = selected.height;
      active_native_frame = selected.native_frame;
      timing = std::move(selected.timing);
      selected.timing = {};
      if (!selected.bytes.empty()) {
        const size_t y_size = static_cast<size_t>(source_width) * source_height;
        y_data = selected.bytes.data();
        uv_data = selected.bytes.data() + y_size;
      }
      for (size_t index = 0; index < impl_->frames->slots.size(); ++index) {
        auto &slot = impl_->frames->slots[index];
        if (index != slot_index && slot.use == SlotUse::pending &&
            slot.remote_id == remote_id) {
          if (slot.timing.stats && replaced_count < replaced_timings.size()) {
            replaced_timings[replaced_count++] = std::move(slot.timing);
          }
          slot.timing = {};
          slot.use = SlotUse::available;
          slot.valid = false;
          slot.native_frame.Reset();
        }
      }
    }
  }
  if (replaced_count > 0) {
    const auto now = VideoLatencyFrame::Clock::now();
    for (size_t index = 0; index < replaced_count; ++index) {
      RecordReplacedStage(replaced_timings[index], now);
    }
  }
#if defined(_WIN32)
  if (impl_->swap_interval_zero_wanted && impl_->gl.wgl_swap_interval &&
      (impl_->last_swap_interval_width != target_width ||
       impl_->last_swap_interval_height != target_height)) {
    impl_->gl.wgl_swap_interval(0);
    impl_->last_swap_interval_width = target_width;
    impl_->last_swap_interval_height = target_height;
  }
#endif

  GLint previous_program = 0;
  GLint previous_active_texture = GL_TEXTURE0;
  GLint previous_array_buffer = 0;
  GLint previous_unpack_buffer = 0;
  GLint previous_unpack_alignment = 4;
  GLint previous_unpack_row_length = 0;
  GLint previous_unpack_skip_rows = 0;
  GLint previous_unpack_skip_pixels = 0;
  GLint previous_viewport[4] = {};
  GLint previous_scissor_box[4] = {};
  GLfloat previous_clear_color[4] = {};
  GLboolean previous_color_mask[4] = {};
  glGetIntegerv(GL_CURRENT_PROGRAM, &previous_program);
  glGetIntegerv(GL_ACTIVE_TEXTURE, &previous_active_texture);
  glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &previous_array_buffer);
  if (impl_->pixel_unpack_buffer_available) {
    glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &previous_unpack_buffer);
    impl_->gl.bind_buffer(GL_PIXEL_UNPACK_BUFFER, 0);
  }
  if (impl_->unpack_subimage_available) {
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &previous_unpack_row_length);
    glGetIntegerv(GL_UNPACK_SKIP_ROWS, &previous_unpack_skip_rows);
    glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &previous_unpack_skip_pixels);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
  }
  glGetIntegerv(GL_UNPACK_ALIGNMENT, &previous_unpack_alignment);
  glGetIntegerv(GL_VIEWPORT, previous_viewport);
  glGetIntegerv(GL_SCISSOR_BOX, previous_scissor_box);
  glGetFloatv(GL_COLOR_CLEAR_VALUE, previous_clear_color);
  glGetBooleanv(GL_COLOR_WRITEMASK, previous_color_mask);
  const bool blend_enabled = IsEnabled(GL_BLEND);
  const bool cull_enabled = IsEnabled(GL_CULL_FACE);
  const bool depth_enabled = IsEnabled(GL_DEPTH_TEST);
  const bool scissor_enabled = IsEnabled(GL_SCISSOR_TEST);
  const bool stencil_enabled = IsEnabled(GL_STENCIL_TEST);

  impl_->gl.active_texture(GL_TEXTURE0);
  GLint previous_texture_0 = 0;
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_texture_0);
  impl_->gl.active_texture(GL_TEXTURE1);
  GLint previous_texture_1 = 0;
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_texture_1);

  GLint previous_vertex_array = 0;
  VertexAttribState position_state;
  VertexAttribState texcoord_state;
  if (impl_->vertex_array != 0) {
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &previous_vertex_array);
    impl_->gl.bind_vertex_array(impl_->vertex_array);
  } else {
    position_state = CaptureVertexAttrib(
        impl_->gl, static_cast<GLuint>(impl_->position_location));
    texcoord_state = CaptureVertexAttrib(
        impl_->gl, static_cast<GLuint>(impl_->texcoord_location));
  }

  glDisable(GL_BLEND);
  glDisable(GL_CULL_FACE);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_STENCIL_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glViewport(0, 0, target_width, target_height);
  // Keep the framebuffer clear transparent for Slint's overlay and rounded
  // window corners. The video-surface clear below makes only the content area
  // opaque, so letterbox and no-frame pixels never expose the desktop.
  glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
  glClear(GL_COLOR_BUFFER_BIT);

  bool upload_succeeded = true;
  if (slot_index != kFrameSlotCount) {
    const size_t y_size = static_cast<size_t>(source_width) * source_height;
    const size_t required_size = y_size + y_size / 2U;
    bool should_upload = true;
    bool use_pixel_unpack_buffer = false;
    bool use_d3d11_interop = false;
    size_t cuda_upload_slot = 0;
    if (const MiniRtcNativeVideoFrame *native = active_native_frame.Get()) {
      if (native->type == MiniRtcNativeVideoFrameCpuNv12 &&
          native->payload.cpu_nv12.y_stride == native->width &&
          native->payload.cpu_nv12.uv_stride == native->width) {
        y_data = native->payload.cpu_nv12.y_plane;
        uv_data = native->payload.cpu_nv12.uv_plane;
      } else if (native->type == MiniRtcNativeVideoFrameD3D11Bgra) {
#if defined(_WIN32)
        size_t d3d11_entry_index = kMaxD3D11InteropTextures;
        if (impl_->PrepareD3D11Frame(active_native_frame, &d3d11_entry_index)) {
          use_d3d11_interop = true;
          should_upload = false;
          impl_->texture_width = source_width;
          impl_->texture_height = source_height;
          impl_->uploaded_stream.assign(remote_id);
          impl_->uploaded_sequence = sequence;
          impl_->uploaded_timing = timing;
          impl_->uploaded_rgb_input = true;
          impl_->displayed_d3d11_frame = active_native_frame;
          impl_->displayed_d3d11_entry = d3d11_entry_index;
          if (!impl_->d3d11_native_logged) {
            LOG_INFO("Native D3D11/OpenGL zero-copy interop active ({}x{})",
                     source_width, source_height);
            impl_->d3d11_native_logged = true;
          }
        } else if (!impl_->d3d11_fallback_logged) {
          LOG_WARN("D3D11/OpenGL zero-copy interop unavailable; falling back "
                   "to CPU NV12 upload");
          impl_->d3d11_fallback_logged = true;
        }
#endif
      } else if (native->type == MiniRtcNativeVideoFrameCudaNv12) {
#if CROSSDESK_OPENGL_CUDA_INTEROP
        const auto cuda_result = impl_->CopyCudaFrameToUploadBuffer(
            active_native_frame, &cuda_upload_slot);
        use_pixel_unpack_buffer =
            cuda_result == OpenGlVideoRenderer::Impl::CudaUploadResult::ready;
        should_upload =
            cuda_result != OpenGlVideoRenderer::Impl::CudaUploadResult::busy;
        if (use_pixel_unpack_buffer && !impl_->cuda_native_logged) {
          LOG_INFO("Native NV12 using asynchronous CUDA/OpenGL ring");
          impl_->cuda_native_logged = true;
        }
        if (should_upload && !use_pixel_unpack_buffer &&
            !impl_->cuda_fallback_logged) {
          LOG_WARN("CUDA/OpenGL native upload unavailable; using CPU fallback");
          impl_->cuda_fallback_logged = true;
        }
#endif
      }

      if (should_upload && !use_pixel_unpack_buffer && !use_d3d11_interop &&
          (!y_data || !uv_data)) {
        if (impl_->cpu_fallback.size() != required_size) {
          impl_->cpu_fallback.resize(required_size);
        }
        if (native->copy_to_nv12(native->owner, impl_->cpu_fallback.data(),
                                 impl_->cpu_fallback.size()) == 0) {
          y_data = impl_->cpu_fallback.data();
          uv_data = impl_->cpu_fallback.data() + y_size;
        } else {
          upload_succeeded = false;
        }
      }
    }
    if (should_upload && !use_pixel_unpack_buffer && (!y_data || !uv_data)) {
      upload_succeeded = false;
    }

    GLuint upload_y_texture = impl_->y_texture;
    GLuint upload_uv_texture = impl_->uv_texture;
#if CROSSDESK_OPENGL_CUDA_INTEROP
    if (should_upload && upload_succeeded && use_pixel_unpack_buffer) {
      auto &cuda_slot = impl_->cuda_upload_slots[cuda_upload_slot];
      upload_succeeded = impl_->PrepareCudaTextures(cuda_slot);
      upload_y_texture = cuda_slot.y_texture;
      upload_uv_texture = cuda_slot.uv_texture;
      if (!upload_succeeded) {
        impl_->DisableCudaInterop();
      }
    }
#endif
    if (should_upload && upload_succeeded) {
      glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
      impl_->gl.active_texture(GL_TEXTURE0);
      glBindTexture(GL_TEXTURE_2D, upload_y_texture);
      impl_->gl.active_texture(GL_TEXTURE1);
      glBindTexture(GL_TEXTURE_2D, upload_uv_texture);
      if (use_pixel_unpack_buffer) {
#if CROSSDESK_OPENGL_CUDA_INTEROP
        impl_->gl.bind_buffer(
            GL_PIXEL_UNPACK_BUFFER,
            impl_->cuda_upload_slots[cuda_upload_slot].buffer);
#endif
      }
      const void *y_pixels = use_pixel_unpack_buffer
                                 ? nullptr
                                 : static_cast<const void *>(y_data);
      const void *uv_pixels =
          use_pixel_unpack_buffer
              ? reinterpret_cast<const void *>(static_cast<uintptr_t>(y_size))
              : static_cast<const void *>(uv_data);
      int uploaded_texture_width = impl_->cpu_texture_width;
      int uploaded_texture_height = impl_->cpu_texture_height;
#if CROSSDESK_OPENGL_CUDA_INTEROP
      if (use_pixel_unpack_buffer) {
        uploaded_texture_width =
            impl_->cuda_upload_slots[cuda_upload_slot].texture_width;
        uploaded_texture_height =
            impl_->cuda_upload_slots[cuda_upload_slot].texture_height;
      }
#endif
      const bool needs_upload_error_check =
          use_pixel_unpack_buffer || !impl_->cpu_upload_verified ||
          uploaded_texture_width != source_width ||
          uploaded_texture_height != source_height;
      if (needs_upload_error_check) {
        impl_->draw_verified = false;
        while (glGetError() != GL_NO_ERROR) {
        }
      }
      if (uploaded_texture_width != source_width ||
          uploaded_texture_height != source_height) {
        if (!use_pixel_unpack_buffer) {
          impl_->cpu_upload_verified = false;
        }
        impl_->gl.active_texture(GL_TEXTURE0);
        glTexImage2D(GL_TEXTURE_2D, 0,
                     impl_->modern_gl ? GL_R8 : GL_LUMINANCE, source_width,
                     source_height, 0,
                     impl_->modern_gl ? GL_RED : GL_LUMINANCE, GL_UNSIGNED_BYTE,
                     y_pixels);
        impl_->gl.active_texture(GL_TEXTURE1);
        glTexImage2D(GL_TEXTURE_2D, 0,
                     impl_->modern_gl ? GL_RG8 : GL_LUMINANCE_ALPHA,
                     source_width / 2, source_height / 2, 0,
                     impl_->modern_gl ? GL_RG : GL_LUMINANCE_ALPHA,
                     GL_UNSIGNED_BYTE, uv_pixels);
      } else {
        impl_->gl.active_texture(GL_TEXTURE0);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, source_width, source_height,
                        impl_->modern_gl ? GL_RED : GL_LUMINANCE,
                        GL_UNSIGNED_BYTE, y_pixels);
        impl_->gl.active_texture(GL_TEXTURE1);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, source_width / 2,
                        source_height / 2,
                        impl_->modern_gl ? GL_RG : GL_LUMINANCE_ALPHA,
                        GL_UNSIGNED_BYTE, uv_pixels);
      }
      const GLenum upload_error =
          needs_upload_error_check ? glGetError() : GL_NO_ERROR;
      upload_succeeded = upload_error == GL_NO_ERROR;
      if (upload_succeeded) {
        impl_->texture_width = source_width;
        impl_->texture_height = source_height;
        impl_->uploaded_stream.assign(remote_id);
        impl_->uploaded_sequence = sequence;
        impl_->uploaded_timing = timing;
        impl_->uploaded_rgb_input = false;
#if defined(_WIN32)
        impl_->displayed_d3d11_frame.Reset();
        impl_->displayed_d3d11_entry = kMaxD3D11InteropTextures;
#endif
        if (!use_pixel_unpack_buffer) {
          impl_->cpu_texture_width = source_width;
          impl_->cpu_texture_height = source_height;
          impl_->cpu_upload_verified = true;
        }
#if CROSSDESK_OPENGL_CUDA_INTEROP
        if (use_pixel_unpack_buffer) {
          auto &cuda_slot = impl_->cuda_upload_slots[cuda_upload_slot];
          cuda_slot.texture_width = source_width;
          cuda_slot.texture_height = source_height;
          impl_->displayed_cuda_upload_slot = cuda_upload_slot;
        } else {
          impl_->displayed_cuda_upload_slot = kCudaUploadSlotCount;
        }
#endif
      } else {
        impl_->uploaded_timing = {};
        LOG_WARN("OpenGL NV12 texture upload failed, error={}", upload_error);
#if CROSSDESK_OPENGL_CUDA_INTEROP
        if (use_pixel_unpack_buffer) {
          // No draw fence will cover this failed upload. The upload handle retains its source
          // until the upload handle is destroyed.
          impl_->DisableCudaInterop();
        }
#endif
      }
    }
  }

  {
    std::lock_guard lock(impl_->frames->mutex);
    if (slot_index != kFrameSlotCount) {
      auto &slot = impl_->frames->slots[slot_index];
      if (slot.sequence == sequence && slot.use == SlotUse::uploading) {
        if (upload_succeeded && active_native_frame &&
            sequence >= impl_->frames->latest_native_sequence) {
          impl_->frames->latest_native_frame = active_native_frame;
          impl_->frames->latest_native_stream.assign(remote_id);
          impl_->frames->latest_native_width = source_width;
          impl_->frames->latest_native_height = source_height;
          impl_->frames->latest_native_sequence = sequence;
        }
        slot.native_frame.Reset();
        slot.use = SlotUse::available;
      }
    }
  }

  const int content_y = std::clamp(top_inset_pixels, 0, target_height);
  const int content_height = target_height - content_y;
  const bool has_video =
      upload_succeeded && impl_->uploaded_stream == remote_id &&
      impl_->texture_width > 0 && impl_->texture_height > 0 &&
      content_height > 0;
  int video_x = 0;
  int video_y = content_y;
  int video_width = target_width;
  int video_height = content_height;
  if (has_video) {
    source_width = impl_->texture_width;
    source_height = impl_->texture_height;
    sequence = impl_->uploaded_sequence;
    const double source_aspect =
        static_cast<double>(source_width) / source_height;
    const double target_aspect =
        static_cast<double>(target_width) / content_height;
    if (source_aspect > target_aspect) {
      video_height =
          std::max(1, static_cast<int>(target_width / source_aspect + 0.5));
      video_y = content_y + (content_height - video_height) / 2;
    } else {
      video_width =
          std::max(1, static_cast<int>(content_height * source_aspect + 0.5));
      video_x = (target_width - video_width) / 2;
    }
    if (zoom != 1.0f) {
      video_width = static_cast<int>(std::lround(video_width * zoom));
      video_height = static_cast<int>(std::lround(video_height * zoom));
      video_x = (target_width - video_width) / 2 + pan_x;
      video_y = content_y + (content_height - video_height) / 2 + pan_y;
    }
  }

  const std::array<int, 4> render_size{
      source_width, source_height, video_width, video_height};
  const bool check_draw_errors =
      !impl_->draw_verified || !upload_succeeded ||
      (has_video && impl_->logged_render_size != render_size);
  if (check_draw_errors) {
    while (glGetError() != GL_NO_ERROR) {
    }
  }
  GLuint displayed_y_texture = impl_->y_texture;
  GLuint displayed_uv_texture = impl_->uv_texture;
#if CROSSDESK_OPENGL_CUDA_INTEROP
  if (impl_->displayed_cuda_upload_slot < impl_->cuda_upload_slots.size()) {
    const auto &cuda_slot =
        impl_->cuda_upload_slots[impl_->displayed_cuda_upload_slot];
    displayed_y_texture = cuda_slot.y_texture;
    displayed_uv_texture = cuda_slot.uv_texture;
  }
#endif
  const bool needs_downscale = has_video && impl_->scaling_available &&
      (source_width > video_width || source_height > video_height);
  const bool reuse_scaled = needs_downscale &&
      impl_->scaled_sequence == impl_->uploaded_sequence &&
      impl_->scale_sizes[1] == std::pair{video_width, video_height};
#if defined(_WIN32)
  HANDLE locked_dx_object = nullptr;
  const bool use_active_d3d11 = has_video && impl_->uploaded_rgb_input &&
      impl_->d3d11_dx_device != nullptr &&
      impl_->displayed_d3d11_entry < kMaxD3D11InteropTextures &&
      impl_->d3d11_entries[impl_->displayed_d3d11_entry].dx_object != nullptr;
  if (has_video && impl_->uploaded_rgb_input && !reuse_scaled) {
    if (!use_active_d3d11) {
      upload_succeeded = false;
    } else {
      auto &entry = impl_->d3d11_entries[impl_->displayed_d3d11_entry];
      if (impl_->gl.wgl_dx_lock_objects(impl_->d3d11_dx_device, 1,
                                        &entry.dx_object)) {
        locked_dx_object = entry.dx_object;
        displayed_y_texture = entry.gl_texture;
        if (!entry.configured) {
          impl_->gl.active_texture(GL_TEXTURE0);
          glBindTexture(GL_TEXTURE_2D, entry.gl_texture);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
          glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
          entry.configured = true;
        }
      } else {
        LOG_WARN("WGL_NV_DX_interop2 lock failed (err={}); disabling zero-copy",
                 GetLastError());
        impl_->d3d11_interop_disabled = true;
        impl_->ReleaseD3D11Interop();
        upload_succeeded = false;
      }
    }
  }
#endif
  impl_->gl.use_program(impl_->program);
  impl_->gl.uniform_1i(impl_->y_texture_location, 0);
  impl_->gl.uniform_1i(impl_->uv_texture_location, 1);
  impl_->gl.bind_buffer(GL_ARRAY_BUFFER, impl_->vertex_buffer);
  impl_->gl.vertex_attrib_pointer(
      static_cast<GLuint>(impl_->position_location), 2, GL_FLOAT, GL_FALSE,
      4 * static_cast<GLsizei>(sizeof(GLfloat)), nullptr);
  impl_->gl.vertex_attrib_pointer(
      static_cast<GLuint>(impl_->texcoord_location), 2, GL_FLOAT, GL_FALSE,
      4 * static_cast<GLsizei>(sizeof(GLfloat)),
      reinterpret_cast<const void *>(2 * sizeof(GLfloat)));
  impl_->gl.enable_vertex_attrib_array(
      static_cast<GLuint>(impl_->position_location));
  impl_->gl.enable_vertex_attrib_array(
      static_cast<GLuint>(impl_->texcoord_location));
  const bool draw_enabled = has_video && upload_succeeded;
  const bool downscaled = draw_enabled &&
      (source_width > video_width || source_height > video_height) &&
      impl_->ScaleVideo(displayed_y_texture, displayed_uv_texture, source_width,
                        source_height, video_width, video_height,
                        impl_->uploaded_rgb_input);
  if (content_y > 0) {
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, target_width, content_height);
  }
  if (content_height > 0) {
    // Fill the video surface with opaque black before drawing the frame. The
    // shader's rounded coverage keeps only the custom window corners clear,
    // while letterbox, zoom and no-frame pixels stay independent of the
    // transparent framebuffer underneath.
    impl_->DrawVideo(displayed_y_texture, displayed_uv_texture, target_width,
                     target_height, target_width, target_height, 0, 0,
                     target_width, target_height,
                     std::clamp(corner_radius_pixels, 0,
                                std::min(target_width, target_height) / 2),
                     false, false);
    impl_->DrawVideo(
        downscaled ? impl_->scale_textures[1] : displayed_y_texture,
        displayed_uv_texture, downscaled ? video_width : source_width,
        downscaled ? video_height : source_height, target_width, target_height,
        video_x, video_y, video_width, video_height,
        std::clamp(corner_radius_pixels, 0,
                   std::min(target_width, target_height) / 2),
        draw_enabled, downscaled, 0.0f, 0.0f, impl_->uploaded_rgb_input);
  }
#if defined(_WIN32)
  if (locked_dx_object && impl_->d3d11_dx_device) {
    glFlush();
    impl_->gl.wgl_dx_unlock_objects(impl_->d3d11_dx_device, 1,
                                    &locked_dx_object);
  }
#endif
  if (draw_enabled && impl_->logged_render_size != render_size) {
    LOG_INFO("OpenGL video presentation: source={}x{}, display={}x{} physical "
             "pixels, filter={}", source_width, source_height, video_width,
             video_height, downscaled ? "Lanczos2" : "linear");
    impl_->logged_render_size = render_size;
  }
#if CROSSDESK_OPENGL_CUDA_INTEROP
  if (impl_->displayed_cuda_upload_slot < impl_->cuda_upload_slots.size()) {
    auto &cuda_slot =
        impl_->cuda_upload_slots[impl_->displayed_cuda_upload_slot];
    if (cuda_slot.fence) {
      impl_->gl.delete_sync(cuda_slot.fence);
    }
    cuda_slot.fence =
        impl_->gl.fence_sync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    if (!cuda_slot.fence) {
      glFinish();
      impl_->DisableCudaInterop();
    }
  }
#endif
  const GLenum draw_error = check_draw_errors ? glGetError() : GL_NO_ERROR;
  if (has_video && draw_error == GL_NO_ERROR && impl_->uploaded_timing.stats) {
    const VideoLatencyFrame submitted_timing = std::move(impl_->uploaded_timing);
    impl_->uploaded_timing = {};
    const auto committed_at = VideoLatencyFrame::Clock::now();
    submitted_timing.stats->MutableRenderStages().commits.fetch_add(
        1, std::memory_order_relaxed);
    submitted_timing.MarkStage(VideoFrameStage::committed, committed_at);
    submitted_timing.MarkSubmitted(committed_at);
  }
  RenderOutcome outcome{
      !upload_succeeded || draw_error != GL_NO_ERROR
          ? RenderResult::failed
          : has_video ? RenderResult::rendered : RenderResult::empty,
      has_video ? source_width : 0, has_video ? source_height : 0,
      has_video ? sequence : 0};

  if (outcome.result == RenderResult::failed) {
    LOG_WARN("OpenGL NV12 presentation failed: upload={}, draw_error={}, "
             "vao={}; disabling native video until the context is recreated",
             upload_succeeded, draw_error, impl_->vertex_array);
  }

  if (impl_->vertex_array != 0) {
    impl_->gl.bind_vertex_array(static_cast<GLuint>(previous_vertex_array));
  } else {
    RestoreVertexAttrib(impl_->gl, static_cast<GLuint>(impl_->position_location),
                        position_state);
    RestoreVertexAttrib(impl_->gl, static_cast<GLuint>(impl_->texcoord_location),
                        texcoord_state);
  }
  impl_->gl.bind_buffer(GL_ARRAY_BUFFER,
                        static_cast<GLuint>(previous_array_buffer));
  if (impl_->pixel_unpack_buffer_available) {
    impl_->gl.bind_buffer(GL_PIXEL_UNPACK_BUFFER,
                          static_cast<GLuint>(previous_unpack_buffer));
  }
  if (impl_->unpack_subimage_available) {
    glPixelStorei(GL_UNPACK_ROW_LENGTH, previous_unpack_row_length);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, previous_unpack_skip_rows);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, previous_unpack_skip_pixels);
  }
  impl_->gl.active_texture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous_texture_0));
  impl_->gl.active_texture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous_texture_1));
  impl_->gl.active_texture(static_cast<GLenum>(previous_active_texture));
  impl_->gl.use_program(static_cast<GLuint>(previous_program));
  glPixelStorei(GL_UNPACK_ALIGNMENT, previous_unpack_alignment);
  glViewport(previous_viewport[0], previous_viewport[1], previous_viewport[2],
             previous_viewport[3]);
  glScissor(previous_scissor_box[0], previous_scissor_box[1],
            previous_scissor_box[2], previous_scissor_box[3]);
  glClearColor(previous_clear_color[0], previous_clear_color[1],
               previous_clear_color[2], previous_clear_color[3]);
  glColorMask(previous_color_mask[0], previous_color_mask[1],
              previous_color_mask[2], previous_color_mask[3]);
  RestoreCapability(GL_BLEND, blend_enabled);
  RestoreCapability(GL_CULL_FACE, cull_enabled);
  RestoreCapability(GL_DEPTH_TEST, depth_enabled);
  RestoreCapability(GL_SCISSOR_TEST, scissor_enabled);
  RestoreCapability(GL_STENCIL_TEST, stencil_enabled);
  const GLenum restore_error = check_draw_errors ? glGetError() : GL_NO_ERROR;
  if (restore_error != GL_NO_ERROR) {
    LOG_WARN("OpenGL NV12 state restoration failed, error={}", restore_error);
    outcome.result = RenderResult::failed;
  } else if (check_draw_errors && upload_succeeded && has_video &&
             draw_error == GL_NO_ERROR) {
    impl_->draw_verified = true;
  }
  if (outcome.result == RenderResult::failed) {
    // Keep the last decoded frame available for a CPU snapshot. GL resources
    // are released by RenderingTeardown while the owning context is current.
    std::lock_guard lock(impl_->frames->mutex);
    impl_->ready.store(false, std::memory_order_release);
  }
  return outcome;
}

bool OpenGlVideoRenderer::CopyLatestNv12(
    std::string_view remote_id, std::vector<unsigned char> *output, int *width,
    int *height) const {
  if (!output || !width || !height) {
    return false;
  }
  std::vector<unsigned char> cpu_frame;
  NativeVideoFrameRef native_frame;
  {
    std::lock_guard lock(impl_->frames->mutex);
    const FrameSlot *newest = nullptr;
    for (const auto &slot : impl_->frames->slots) {
      const bool has_pixels =
          !slot.bytes.empty() || static_cast<bool>(slot.native_frame);
      if (slot.valid && has_pixels && slot.remote_id == remote_id &&
          (!newest || slot.sequence > newest->sequence)) {
        newest = &slot;
      }
    }
    const uint64_t slot_seq = newest ? newest->sequence : 0;
    if (impl_->frames->latest_native_frame &&
        impl_->frames->latest_native_stream == remote_id &&
        impl_->frames->latest_native_sequence >= slot_seq) {
      *width = impl_->frames->latest_native_width;
      *height = impl_->frames->latest_native_height;
      native_frame = impl_->frames->latest_native_frame;
    } else if (newest) {
      *width = newest->width;
      *height = newest->height;
      cpu_frame = newest->bytes;
      native_frame = newest->native_frame;
    } else {
      return false;
    }
  }

  if (!cpu_frame.empty()) {
    *output = std::move(cpu_frame);
    return true;
  }
  if (const MiniRtcNativeVideoFrame *native = native_frame.Get()) {
    const size_t required_size =
        static_cast<size_t>(native->width) * native->height * 3U / 2U;
    output->resize(required_size);
    return native->copy_to_nv12(native->owner, output->data(),
                                output->size()) == 0;
  }
  return false;
}

} // namespace crossdesk
