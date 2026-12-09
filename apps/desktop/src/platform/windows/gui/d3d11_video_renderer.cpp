#include "platform/windows/gui/d3d11_video_renderer.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <GL/gl.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <mmsystem.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#include "platform/common/gui/native_video_frame_ref.h"
#include "platform/common/gui/opengl_video_renderer.h"
#include "platform/windows/gui/d3d11_cpu_frame.h"
#include "rd_log.h"

namespace crossdesk {
namespace {

using Microsoft::WRL::ComPtr;

// OpenGL constants absent from Windows SDK's GL 1.1 <GL/gl.h>.
constexpr GLenum kGlFramebuffer = 0x8D40;
constexpr GLenum kGlReadFramebuffer = 0x8CA8;
constexpr GLenum kGlDrawFramebuffer = 0x8CA9;
constexpr GLenum kGlDrawFramebufferBinding = 0x8CA6;
constexpr GLenum kGlReadFramebufferBinding = 0x8CAA;
constexpr GLenum kGlColorAttachment0 = 0x8CE0;
constexpr GLenum kGlFramebufferComplete = 0x8CD5;
constexpr GLenum kWglAccessReadWriteNv = 0x0001;
constexpr size_t kMaxPresentedTimestamps = 128;
constexpr size_t kMaxCachedNv12Srvs = 8;

using PfnGlGenFramebuffers = void(APIENTRY*)(GLsizei, GLuint*);
using PfnGlDeleteFramebuffers = void(APIENTRY*)(GLsizei, const GLuint*);
using PfnGlBindFramebuffer = void(APIENTRY*)(GLenum, GLuint);
using PfnGlFramebufferTexture2D = void(APIENTRY*)(GLenum, GLenum, GLenum,
                                                  GLuint, GLint);
using PfnGlCheckFramebufferStatus = GLenum(APIENTRY*)(GLenum);
using PfnGlBlitFramebuffer = void(APIENTRY*)(GLint, GLint, GLint, GLint, GLint,
                                             GLint, GLint, GLint, GLbitfield,
                                             GLenum);
using PfnWglSwapIntervalExt = BOOL(WINAPI*)(int);
using PfnWglDxOpenDeviceNv = HANDLE(WINAPI*)(void*);
using PfnWglDxCloseDeviceNv = BOOL(WINAPI*)(HANDLE);
using PfnWglDxRegisterObjectNv = HANDLE(WINAPI*)(HANDLE, void*, GLuint, GLenum,
                                                 GLenum);
using PfnWglDxUnregisterObjectNv = BOOL(WINAPI*)(HANDLE, HANDLE);
using PfnWglDxLockObjectsNv = BOOL(WINAPI*)(HANDLE, GLint, HANDLE*);
using PfnWglDxUnlockObjectsNv = BOOL(WINAPI*)(HANDLE, GLint, HANDLE*);

template <typename Fn>
bool LoadWglProc(Fn* out, const char* name) {
  *out = nullptr;
  PROC proc = wglGetProcAddress(name);
  if (!proc || proc == reinterpret_cast<PROC>(1) ||
      proc == reinterpret_cast<PROC>(2) || proc == reinterpret_cast<PROC>(3) ||
      proc == reinterpret_cast<PROC>(-1)) {
    return false;
  }
  *out = reinterpret_cast<Fn>(proc);
  return true;
}

bool EnvDisabled(const char* name) {
  char* buf = nullptr;
  size_t len = 0;
  if (_dupenv_s(&buf, &len, name) != 0 || !buf) {
    return false;
  }
  const bool disabled =
      std::strcmp(buf, "0") == 0 || _stricmp(buf, "false") == 0 ||
      _stricmp(buf, "off") == 0;
  std::free(buf);
  return disabled;
}

std::atomic<int> g_active_dcomp_renderers{0};

void AcquireDirectNv12Preference() {
  if (g_active_dcomp_renderers.fetch_add(1, std::memory_order_acq_rel) == 0) {
    MiniRtcSetPreferDirectD3D11Nv12Decode(true);
  }
}

void ReleaseDirectNv12Preference() {
  if (g_active_dcomp_renderers.fetch_sub(1, std::memory_order_acq_rel) == 1) {
    MiniRtcSetPreferDirectD3D11Nv12Decode(false);
  }
}

// Single-pass HLSL shader: renders NV12 (BT.601/BT.709, limited/full) or BGRA
// into an opaque composition swapchain with 2x2 supersampled bilinear filtering
// when downscaling (sharp desktop text, zero ringing, <0.15 ms at 4K).
constexpr const char* kVideoShaderSource = R"hlsl(
cbuffer RenderParams : register(b0) {
  float4 rect_ndc;        // (left, top, right, bottom) in NDC
  float4 uv_step;         // (dx, dy, downscale_flag, mode: 0=NV12, 1=BGRA)
  float4 color_flags;     // (bt709, full_range, 0, 0)
};

struct VSOut {
  float4 pos : SV_Position;
  float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint id : SV_VertexID) {
  float2 corner = float2((id & 1u) ? 1.0f : 0.0f, (id & 2u) ? 1.0f : 0.0f);
  VSOut o;
  o.pos = float4(
      lerp(rect_ndc.x, rect_ndc.z, corner.x),
      lerp(rect_ndc.y, rect_ndc.w, corner.y),
      0.0f, 1.0f);
  o.uv = corner;
  return o;
}

Texture2D<float>  tex_y    : register(t0);
Texture2D<float2> tex_uv   : register(t1);
Texture2D<float4> tex_bgra : register(t2);
SamplerState      samp_lin : register(s0);

float3 YuvToRgb(float y, float2 uv_sample) {
  float u = uv_sample.x - (128.0f / 255.0f);
  float v = uv_sample.y - (128.0f / 255.0f);
  if (color_flags.y > 0.5f) {
    if (color_flags.x > 0.5f) {
      // BT.709 full
      return saturate(float3(
          y + 1.5748f * v,
          y - 0.187324f * u - 0.468124f * v,
          y + 1.8556f * u));
    }
    // BT.601 full
    return saturate(float3(
        y + 1.402f * v,
        y - 0.344136f * u - 0.714136f * v,
        y + 1.772f * u));
  }
  float yp = (y - (16.0f / 255.0f)) * (255.0f / 219.0f);
  if (color_flags.x > 0.5f) {
    // BT.709 limited
    return saturate(float3(
        yp + 1.79274107f * v,
        yp - 0.21324861f * u - 0.53290933f * v,
        yp + 2.11240179f * u));
  }
  // BT.601 limited
  return saturate(float3(
      yp + 1.59602678f * v,
      yp - 0.39176229f * u - 0.81296765f * v,
      yp + 2.01723214f * u));
}

float3 SampleVideo(float2 uv) {
  if (uv_step.w > 0.5f) {
    return tex_bgra.SampleLevel(samp_lin, uv, 0).rgb;
  }
  float y = tex_y.SampleLevel(samp_lin, uv, 0);
  float2 c = tex_uv.SampleLevel(samp_lin, uv, 0);
  return YuvToRgb(y, c);
}

float4 PSMain(VSOut i) : SV_Target {
  if (uv_step.z > 0.5f) {
    float2 d = uv_step.xy;
    float3 sum =
        SampleVideo(i.uv + float2(-d.x, -d.y)) +
        SampleVideo(i.uv + float2( d.x, -d.y)) +
        SampleVideo(i.uv + float2(-d.x,  d.y)) +
        SampleVideo(i.uv + float2( d.x,  d.y));
    return float4(sum * 0.25f, 1.0f);
  }
  return float4(SampleVideo(i.uv), 1.0f);
}
)hlsl";

struct RenderParamsCB {
  float rect_ndc[4];
  float uv_step[4];
  float color_flags[4];
};

struct WglInteropProcs {
  PfnGlGenFramebuffers gen_framebuffers = nullptr;
  PfnGlDeleteFramebuffers delete_framebuffers = nullptr;
  PfnGlBindFramebuffer bind_framebuffer = nullptr;
  PfnGlFramebufferTexture2D framebuffer_texture_2d = nullptr;
  PfnGlCheckFramebufferStatus check_framebuffer_status = nullptr;
  PfnGlBlitFramebuffer blit_framebuffer = nullptr;
  PfnWglSwapIntervalExt wgl_swap_interval = nullptr;
  PfnWglDxOpenDeviceNv wgl_dx_open_device = nullptr;
  PfnWglDxCloseDeviceNv wgl_dx_close_device = nullptr;
  PfnWglDxRegisterObjectNv wgl_dx_register_object = nullptr;
  PfnWglDxUnregisterObjectNv wgl_dx_unregister_object = nullptr;
  PfnWglDxLockObjectsNv wgl_dx_lock_objects = nullptr;
  PfnWglDxUnlockObjectsNv wgl_dx_unlock_objects = nullptr;

  bool Load() {
    LoadWglProc(&wgl_swap_interval, "wglSwapIntervalEXT");
    return LoadWglProc(&gen_framebuffers, "glGenFramebuffers") &&
           LoadWglProc(&delete_framebuffers, "glDeleteFramebuffers") &&
           LoadWglProc(&bind_framebuffer, "glBindFramebuffer") &&
           LoadWglProc(&framebuffer_texture_2d, "glFramebufferTexture2D") &&
           LoadWglProc(&check_framebuffer_status, "glCheckFramebufferStatus") &&
           LoadWglProc(&blit_framebuffer, "glBlitFramebuffer") &&
           LoadWglProc(&wgl_dx_open_device, "wglDXOpenDeviceNV") &&
           LoadWglProc(&wgl_dx_close_device, "wglDXCloseDeviceNV") &&
           LoadWglProc(&wgl_dx_register_object, "wglDXRegisterObjectNV") &&
           LoadWglProc(&wgl_dx_unregister_object, "wglDXUnregisterObjectNV") &&
           LoadWglProc(&wgl_dx_lock_objects, "wglDXLockObjectsNV") &&
           LoadWglProc(&wgl_dx_unlock_objects, "wglDXUnlockObjectsNV");
  }
};

struct QueuedFrame {
  std::string remote_id;
  NativeVideoFrameRef native;
  D3D11CpuFrame cpu_nv12;
  int width = 0;
  int height = 0;
  uint64_t sequence = 0;
  VideoLatencyFrame timing;
  bool valid = false;

  void Reset() {
    remote_id.clear();
    native.Reset();
    cpu_nv12.reset();
    width = 0;
    height = 0;
    sequence = 0;
    timing = {};
    valid = false;
  }
};

struct ViewportState {
  int target_width = 0;
  int target_height = 0;
  int top_inset = 0;
  float zoom = 1.0f;
  int pan_x = 0;
  int pan_y = 0;

  bool operator==(const ViewportState&) const = default;
};

struct CachedTextureSrvs {
  ID3D11Texture2D* key = nullptr;
  ComPtr<ID3D11ShaderResourceView> srv0;  // Y or BGRA
  ComPtr<ID3D11ShaderResourceView> srv1;  // UV (null for BGRA)
  bool is_bgra = false;
};

bool CompileShaders(ComPtr<ID3DBlob>* vs_blob, ComPtr<ID3DBlob>* ps_blob) {
  ComPtr<ID3DBlob> err;
  HRESULT hr = D3DCompile(kVideoShaderSource, std::strlen(kVideoShaderSource),
                          "farlink_d3d11_video.hlsl", nullptr, nullptr,
                          "VSMain", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                          vs_blob->ReleaseAndGetAddressOf(), &err);
  if (FAILED(hr)) {
    LOG_ERROR("D3D11 VS compile failed (0x{:08x}): {}",
              static_cast<uint32_t>(hr),
              err ? static_cast<const char*>(err->GetBufferPointer()) : "");
    return false;
  }
  err.Reset();
  hr = D3DCompile(kVideoShaderSource, std::strlen(kVideoShaderSource),
                  "farlink_d3d11_video.hlsl", nullptr, nullptr, "PSMain",
                  "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                  ps_blob->ReleaseAndGetAddressOf(), &err);
  if (FAILED(hr)) {
    LOG_ERROR("D3D11 PS compile failed (0x{:08x}): {}",
              static_cast<uint32_t>(hr),
              err ? static_cast<const char*>(err->GetBufferPointer()) : "");
    return false;
  }
  return true;
}

ComPtr<IDXGISwapChain1> CreateCompositionSwapChain(ID3D11Device* device,
                                                   UINT width, UINT height,
                                                   UINT buffer_count,
                                                   DXGI_ALPHA_MODE alpha_mode) {
  if (!device) return nullptr;
  ComPtr<IDXGIDevice> dxgi_dev;
  if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi_dev)))) return nullptr;
  ComPtr<IDXGIAdapter> adapter;
  if (FAILED(dxgi_dev->GetAdapter(&adapter))) return nullptr;
  ComPtr<IDXGIFactory2> factory;
  if (FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) return nullptr;

  DXGI_SWAP_CHAIN_DESC1 desc{};
  desc.Width = std::max<UINT>(1, width);
  desc.Height = std::max<UINT>(1, height);
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.BufferCount = buffer_count;
  desc.Scaling = DXGI_SCALING_STRETCH;
  desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  desc.AlphaMode = alpha_mode;

  ComPtr<IDXGISwapChain1> swapchain;
  const HRESULT hr =
      factory->CreateSwapChainForComposition(device, &desc, nullptr, &swapchain);
  if (FAILED(hr)) {
    LOG_WARN("CreateSwapChainForComposition failed (0x{:08x}, {}x{}, alpha={})",
             static_cast<uint32_t>(hr), desc.Width, desc.Height,
             static_cast<int>(alpha_mode));
    return nullptr;
  }
  return swapchain;
}

}  // namespace

struct WindowsD3D11VideoRenderer::Impl {
  // Lifecycle / fallback state.
  std::atomic<bool> dcomp_active{false};
  std::atomic<bool> ready{false};
  bool direct_nv12_acquired = false;
  bool timer_period_acquired = false;
  std::atomic<bool> video_fallback_requested{false};
  mutable std::mutex fallback_mutex;
  std::shared_ptr<OpenGlVideoRenderer> fallback_opengl;

  std::shared_ptr<OpenGlVideoRenderer> AcquireFallback() const {
    std::lock_guard lock(fallback_mutex);
    return fallback_opengl;
  }

  void NotifyUi() {
    UiNotifyCallback cb;
    {
      std::lock_guard lock(ui_notify_mutex);
      cb = ui_notify;
    }
    if (cb) cb();
  }

  HWND hwnd = nullptr;
  std::mutex ui_notify_mutex;
  UiNotifyCallback ui_notify;

  // Shared compiled HLSL bytecode (device-independent).
  ComPtr<ID3DBlob> vs_blob;
  ComPtr<ID3DBlob> ps_blob;

  // DirectComposition tree (guarded by dcomp_mutex when visual content changes).
  std::mutex dcomp_mutex;
  ComPtr<IDCompositionDevice> dcomp_device;
  ComPtr<IDCompositionTarget> dcomp_target;
  ComPtr<IDCompositionVisual> root_visual;
  ComPtr<IDCompositionVisual> video_visual;
  ComPtr<IDCompositionVisual> ui_visual;

  // UI device + WGL interop (UI thread only while GL context is current).
  WglInteropProcs wgl;
  ComPtr<ID3D11Device> ui_device;
  ComPtr<ID3D11DeviceContext> ui_context;
  ComPtr<IDXGISwapChain1> ui_swapchain;
  ComPtr<ID3D11Texture2D> ui_interop_tex;
  HANDLE wgl_dx_device = nullptr;
  HANDLE ui_dx_object = nullptr;
  GLuint ui_gl_tex = 0;
  GLuint ui_blit_fbo = 0;
  int ui_width = 0;
  int ui_height = 0;

  // Video device + pipeline (video render thread only).
  ComPtr<ID3D11Device> video_device;
  ComPtr<ID3D11DeviceContext> video_context;
  ComPtr<IDXGISwapChain1> video_swapchain;
  ComPtr<ID3D11RenderTargetView> video_rtv;
  ComPtr<ID3D11VertexShader> video_vs;
  ComPtr<ID3D11PixelShader> video_ps;
  ComPtr<ID3D11Buffer> video_cb;
  ComPtr<ID3D11SamplerState> video_sampler;
  ComPtr<ID3D11RasterizerState> video_rs;
  int video_swap_w = 0;
  int video_swap_h = 0;
  bool video_swap_attached = false;

  // SRV cache for pooled D3D11 decoder textures on video_device.
  std::vector<CachedTextureSrvs> srv_cache;
  int srv_cache_w = 0;
  int srv_cache_h = 0;

  // Dynamic textures for CPU NV12 fallback path on video_device.
  ComPtr<ID3D11Texture2D> cpu_y_tex;
  ComPtr<ID3D11Texture2D> cpu_uv_tex;
  ComPtr<ID3D11ShaderResourceView> cpu_y_srv;
  ComPtr<ID3D11ShaderResourceView> cpu_uv_srv;
  int cpu_tex_w = 0;
  int cpu_tex_h = 0;
  D3D11CpuUploadCache cpu_upload;

  // Frame handoff between decode thread, UI thread, and video render thread.
  mutable std::mutex frame_mutex;
  std::condition_variable frame_cv;
  std::string selected_stream;
  QueuedFrame pending_frame;
  QueuedFrame displayed_frame;
  ViewportState viewport;
  bool viewport_dirty = false;
  uint64_t next_sequence = 1;
  bool stop_thread = false;
  std::thread render_thread;

  // Presented metadata & exact timestamps for DisplayFpsEstimator.
  mutable std::mutex presented_mutex;
  std::string presented_stream;
  RenderOutcome last_presented;
  std::vector<std::chrono::steady_clock::time_point> presented_timestamps;
  int last_notified_w = 0;
  int last_notified_h = 0;
  bool notified_first_frame = false;

  void ReleaseVideoDeviceResources() {
    cpu_upload.Reset();
    srv_cache.clear();
    srv_cache_w = 0;
    srv_cache_h = 0;
    cpu_y_srv.Reset();
    cpu_uv_srv.Reset();
    cpu_y_tex.Reset();
    cpu_uv_tex.Reset();
    cpu_tex_w = 0;
    cpu_tex_h = 0;
    video_rtv.Reset();
    video_swapchain.Reset();
    video_vs.Reset();
    video_ps.Reset();
    video_cb.Reset();
    video_sampler.Reset();
    video_rs.Reset();
    video_context.Reset();
    video_device.Reset();
    video_swap_w = 0;
    video_swap_h = 0;
    video_swap_attached = false;
  }

  bool BindVideoDevice(ID3D11Device* target_device, int target_w, int target_h) {
    if (!target_device) return false;
    if (video_device.Get() == target_device && video_swapchain && video_vs &&
        video_ps) {
      return true;
    }

    ReleaseVideoDeviceResources();

    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(target_device->QueryInterface(IID_PPV_ARGS(&mt))) && mt) {
      mt->SetMultithreadProtected(TRUE);
    }

    ComPtr<ID3D11DeviceContext> ctx;
    target_device->GetImmediateContext(&ctx);
    if (!ctx) return false;

    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    if (FAILED(target_device->CreateVertexShader(
            vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr,
            &vs)) ||
        FAILED(target_device->CreatePixelShader(
            ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr,
            &ps))) {
      LOG_ERROR("D3D11VideoRenderer: failed to create shaders on video device");
      return false;
    }

    D3D11_BUFFER_DESC cb_desc{};
    cb_desc.ByteWidth = sizeof(RenderParamsCB);
    cb_desc.Usage = D3D11_USAGE_DYNAMIC;
    cb_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ComPtr<ID3D11Buffer> cb;
    if (FAILED(target_device->CreateBuffer(&cb_desc, nullptr, &cb))) {
      return false;
    }

    D3D11_SAMPLER_DESC samp_desc{};
    samp_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samp_desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp_desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    samp_desc.MaxLOD = D3D11_FLOAT32_MAX;
    ComPtr<ID3D11SamplerState> samp;
    if (FAILED(target_device->CreateSamplerState(&samp_desc, &samp))) {
      return false;
    }

    D3D11_RASTERIZER_DESC rs_desc{};
    rs_desc.FillMode = D3D11_FILL_SOLID;
    rs_desc.CullMode = D3D11_CULL_NONE;
    rs_desc.ScissorEnable = TRUE;
    rs_desc.DepthClipEnable = TRUE;
    ComPtr<ID3D11RasterizerState> rs;
    if (FAILED(target_device->CreateRasterizerState(&rs_desc, &rs))) {
      return false;
    }

    const UINT sw = static_cast<UINT>(std::max(1, target_w));
    const UINT sh = static_cast<UINT>(std::max(1, target_h));
    ComPtr<IDXGISwapChain1> sc = CreateCompositionSwapChain(
        target_device, sw, sh, 3, DXGI_ALPHA_MODE_IGNORE);
    if (!sc) return false;

    ComPtr<ID3D11Texture2D> bb;
    ComPtr<ID3D11RenderTargetView> rtv;
    if (FAILED(sc->GetBuffer(0, IID_PPV_ARGS(&bb))) ||
        FAILED(target_device->CreateRenderTargetView(bb.Get(), nullptr, &rtv))) {
      return false;
    }

    video_device = target_device;
    video_context = std::move(ctx);
    video_vs = std::move(vs);
    video_ps = std::move(ps);
    video_cb = std::move(cb);
    video_sampler = std::move(samp);
    video_rs = std::move(rs);
    video_swapchain = std::move(sc);
    video_rtv = std::move(rtv);
    video_swap_w = static_cast<int>(sw);
    video_swap_h = static_cast<int>(sh);

    {
      std::lock_guard lock(dcomp_mutex);
      if (!dcomp_device || !video_visual) {
        ReleaseVideoDeviceResources();
        return false;
      }
      if (FAILED(video_visual->SetContent(video_swapchain.Get())) ||
          FAILED(dcomp_device->Commit())) {
        LOG_ERROR("D3D11VideoRenderer: failed to bind video swapchain to DComp");
        ReleaseVideoDeviceResources();
        return false;
      }
    }
    video_swap_attached = true;
    LOG_INFO("DirectComposition video swapchain bound ({}x{}, device={})",
             video_swap_w, video_swap_h,
             target_device == ui_device.Get() ? "ui-d3d11" : "decoder-d3d11");
    return true;
  }

  bool EnsureVideoSwapChainSize(int width, int height) {
    if (!video_swapchain || !video_device) return false;
    const int w = std::max(1, width);
    const int h = std::max(1, height);
    if (video_swap_w == w && video_swap_h == h && video_rtv) {
      return true;
    }
    video_context->OMSetRenderTargets(0, nullptr, nullptr);
    video_rtv.Reset();
    const HRESULT hr = video_swapchain->ResizeBuffers(
        0, static_cast<UINT>(w), static_cast<UINT>(h), DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr)) {
      LOG_WARN("DirectComposition video ResizeBuffers({}x{}) failed (0x{:08x})",
               w, h, static_cast<uint32_t>(hr));
      return false;
    }
    ComPtr<ID3D11Texture2D> bb;
    if (FAILED(video_swapchain->GetBuffer(0, IID_PPV_ARGS(&bb))) ||
        FAILED(video_device->CreateRenderTargetView(bb.Get(), nullptr,
                                                    &video_rtv))) {
      return false;
    }
    video_swap_w = w;
    video_swap_h = h;
    return true;
  }

  bool GetOrCreateNativeSrvs(ID3D11Texture2D* tex, int width, int height,
                             bool is_bgra, ID3D11ShaderResourceView** out0,
                             ID3D11ShaderResourceView** out1) {
    if (!tex || !video_device) return false;
    if (srv_cache_w != width || srv_cache_h != height) {
      srv_cache.clear();
      srv_cache_w = width;
      srv_cache_h = height;
    }
    for (const auto& entry : srv_cache) {
      if (entry.key == tex && entry.is_bgra == is_bgra) {
        *out0 = entry.srv0.Get();
        *out1 = entry.srv1.Get();
        return true;
      }
    }

    CachedTextureSrvs entry{};
    entry.key = tex;
    entry.is_bgra = is_bgra;
    if (is_bgra) {
      D3D11_SHADER_RESOURCE_VIEW_DESC d{};
      d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      d.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
      d.Texture2D.MipLevels = 1;
      if (FAILED(video_device->CreateShaderResourceView(tex, &d, &entry.srv0))) {
        return false;
      }
    } else {
      D3D11_SHADER_RESOURCE_VIEW_DESC dy{};
      dy.Format = DXGI_FORMAT_R8_UNORM;
      dy.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
      dy.Texture2D.MipLevels = 1;
      D3D11_SHADER_RESOURCE_VIEW_DESC duv{};
      duv.Format = DXGI_FORMAT_R8G8_UNORM;
      duv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
      duv.Texture2D.MipLevels = 1;
      if (FAILED(video_device->CreateShaderResourceView(tex, &dy, &entry.srv0)) ||
          FAILED(video_device->CreateShaderResourceView(tex, &duv, &entry.srv1))) {
        return false;
      }
    }

    if (srv_cache.size() >= kMaxCachedNv12Srvs) {
      srv_cache.erase(srv_cache.begin());
    }
    *out0 = entry.srv0.Get();
    *out1 = entry.srv1.Get();
    srv_cache.push_back(std::move(entry));
    return true;
  }

  bool UploadCpuNv12(const uint8_t* nv12, int width, int height) {
    if (!nv12 || !video_device || !video_context || width <= 0 || height <= 0 ||
        (width & 1) != 0 || (height & 1) != 0) {
      return false;
    }
    if (cpu_tex_w != width || cpu_tex_h != height || !cpu_y_tex || !cpu_uv_tex) {
      cpu_y_srv.Reset();
      cpu_uv_srv.Reset();
      cpu_y_tex.Reset();
      cpu_uv_tex.Reset();

      D3D11_TEXTURE2D_DESC dy{};
      dy.Width = static_cast<UINT>(width);
      dy.Height = static_cast<UINT>(height);
      dy.MipLevels = 1;
      dy.ArraySize = 1;
      dy.Format = DXGI_FORMAT_R8_UNORM;
      dy.SampleDesc.Count = 1;
      dy.Usage = D3D11_USAGE_DYNAMIC;
      dy.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      dy.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

      D3D11_TEXTURE2D_DESC duv = dy;
      duv.Width = static_cast<UINT>(width / 2);
      duv.Height = static_cast<UINT>(height / 2);
      duv.Format = DXGI_FORMAT_R8G8_UNORM;

      if (FAILED(video_device->CreateTexture2D(&dy, nullptr, &cpu_y_tex)) ||
          FAILED(video_device->CreateTexture2D(&duv, nullptr, &cpu_uv_tex)) ||
          FAILED(video_device->CreateShaderResourceView(cpu_y_tex.Get(), nullptr,
                                                        &cpu_y_srv)) ||
          FAILED(video_device->CreateShaderResourceView(cpu_uv_tex.Get(),
                                                        nullptr, &cpu_uv_srv))) {
        cpu_tex_w = cpu_tex_h = 0;
        return false;
      }
      cpu_tex_w = width;
      cpu_tex_h = height;
    }

    D3D11_MAPPED_SUBRESOURCE map_y{};
    if (FAILED(video_context->Map(cpu_y_tex.Get(), 0, D3D11_MAP_WRITE_DISCARD,
                                  0, &map_y))) {
      return false;
    }
    auto* dst_y = static_cast<uint8_t*>(map_y.pData);
    for (int row = 0; row < height; ++row) {
      std::memcpy(dst_y + static_cast<size_t>(row) * map_y.RowPitch,
                  nv12 + static_cast<size_t>(row) * width,
                  static_cast<size_t>(width));
    }
    video_context->Unmap(cpu_y_tex.Get(), 0);

    D3D11_MAPPED_SUBRESOURCE map_uv{};
    if (FAILED(video_context->Map(cpu_uv_tex.Get(), 0, D3D11_MAP_WRITE_DISCARD,
                                  0, &map_uv))) {
      return false;
    }
    const uint8_t* src_uv = nv12 + static_cast<size_t>(width) * height;
    auto* dst_uv = static_cast<uint8_t*>(map_uv.pData);
    const int uv_rows = height / 2;
    for (int row = 0; row < uv_rows; ++row) {
      std::memcpy(dst_uv + static_cast<size_t>(row) * map_uv.RowPitch,
                  src_uv + static_cast<size_t>(row) * width,
                  static_cast<size_t>(width));
    }
    video_context->Unmap(cpu_uv_tex.Get(), 0);
    return true;
  }

  bool RenderFrameOnVideoThread(const QueuedFrame& frame,
                                const ViewportState& vp, bool is_new_frame) {
    if (vp.target_width <= 0 || vp.target_height <= 0) {
      return false;  // Minimized or not sized yet.
    }

    ID3D11Device* desired_device = ui_device.Get();
    ID3D11Texture2D* native_tex = nullptr;
    bool is_bgra = false;
    bool bt709 = false;
    bool full_range = false;

    if (const auto* nf = frame.native.Get()) {
      if (nf->type == MiniRtcNativeVideoFrameD3D11Nv12Texture &&
          nf->payload.d3d11_nv12_texture.texture &&
          nf->payload.d3d11_nv12_texture.device) {
        desired_device =
            static_cast<ID3D11Device*>(nf->payload.d3d11_nv12_texture.device);
        native_tex = static_cast<ID3D11Texture2D*>(
            nf->payload.d3d11_nv12_texture.texture);
        bt709 = nf->payload.d3d11_nv12_texture.bt709 != 0;
        full_range = nf->payload.d3d11_nv12_texture.full_range != 0;
      } else if (nf->type == MiniRtcNativeVideoFrameD3D11Bgra &&
                 nf->payload.d3d11_bgra.texture &&
                 nf->payload.d3d11_bgra.device) {
        desired_device =
            static_cast<ID3D11Device*>(nf->payload.d3d11_bgra.device);
        native_tex =
            static_cast<ID3D11Texture2D*>(nf->payload.d3d11_bgra.texture);
        is_bgra = true;
      }
    }

    if (!BindVideoDevice(desired_device, vp.target_width, vp.target_height)) {
      return false;
    }
    if (!EnsureVideoSwapChainSize(vp.target_width, vp.target_height)) {
      return false;
    }

    ID3D11ShaderResourceView* srv0 = nullptr;
    ID3D11ShaderResourceView* srv1 = nullptr;
    bool draw_video = false;
    if (frame.valid && frame.width > 0 && frame.height > 0) {
      if (native_tex) {
        draw_video = GetOrCreateNativeSrvs(native_tex, frame.width,
                                           frame.height, is_bgra, &srv0, &srv1);
      } else if (frame.cpu_nv12) {
        if (cpu_upload.Ensure(frame.cpu_nv12, [&](const uint8_t* bytes) {
              return UploadCpuNv12(bytes, frame.width, frame.height);
            })) {
          srv0 = cpu_y_srv.Get();
          srv1 = cpu_uv_srv.Get();
          draw_video = true;
        }
      }
    }

    const int target_w = video_swap_w;
    const int target_h = video_swap_h;
    const int content_y = std::clamp(vp.top_inset, 0, target_h);
    const int content_h = target_h - content_y;

    const float clear_color[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    video_context->OMSetRenderTargets(1, video_rtv.GetAddressOf(), nullptr);
    video_context->ClearRenderTargetView(video_rtv.Get(), clear_color);

    if (draw_video && content_h > 0) {
      int video_x = 0;
      int video_y = content_y;
      int video_w = target_w;
      int video_h = content_h;
      const double src_aspect =
          static_cast<double>(frame.width) / frame.height;
      const double dst_aspect = static_cast<double>(target_w) / content_h;
      if (src_aspect > dst_aspect) {
        video_h = std::max(1, static_cast<int>(target_w / src_aspect + 0.5));
        video_y = content_y + (content_h - video_h) / 2;
      } else {
        video_w = std::max(1, static_cast<int>(content_h * src_aspect + 0.5));
        video_x = (target_w - video_w) / 2;
      }
      if (vp.zoom != 1.0f) {
        video_w = std::max(1, static_cast<int>(std::lround(video_w * vp.zoom)));
        video_h = std::max(1, static_cast<int>(std::lround(video_h * vp.zoom)));
        video_x = (target_w - video_w) / 2 + vp.pan_x;
        video_y = content_y + (content_h - video_h) / 2 + vp.pan_y;
      }

      const float ndc_l = 2.0f * static_cast<float>(video_x) / target_w - 1.0f;
      const float ndc_r =
          2.0f * static_cast<float>(video_x + video_w) / target_w - 1.0f;
      const float ndc_t = 1.0f - 2.0f * static_cast<float>(video_y) / target_h;
      const float ndc_b =
          1.0f - 2.0f * static_cast<float>(video_y + video_h) / target_h;

      const bool downscale =
          frame.width > video_w + 1 || frame.height > video_h + 1;
      RenderParamsCB params{};
      params.rect_ndc[0] = ndc_l;
      params.rect_ndc[1] = ndc_t;
      params.rect_ndc[2] = ndc_r;
      params.rect_ndc[3] = ndc_b;
      params.uv_step[0] = downscale ? (0.25f / static_cast<float>(video_w)) : 0.0f;
      params.uv_step[1] = downscale ? (0.25f / static_cast<float>(video_h)) : 0.0f;
      params.uv_step[2] = downscale ? 1.0f : 0.0f;
      params.uv_step[3] = is_bgra ? 1.0f : 0.0f;
      params.color_flags[0] = bt709 ? 1.0f : 0.0f;
      params.color_flags[1] = full_range ? 1.0f : 0.0f;

      D3D11_MAPPED_SUBRESOURCE mapped_cb{};
      if (SUCCEEDED(video_context->Map(video_cb.Get(), 0,
                                       D3D11_MAP_WRITE_DISCARD, 0,
                                       &mapped_cb))) {
        std::memcpy(mapped_cb.pData, &params, sizeof(params));
        video_context->Unmap(video_cb.Get(), 0);
      }

      D3D11_VIEWPORT d3d_vp{};
      d3d_vp.TopLeftX = 0.0f;
      d3d_vp.TopLeftY = 0.0f;
      d3d_vp.Width = static_cast<float>(target_w);
      d3d_vp.Height = static_cast<float>(target_h);
      d3d_vp.MinDepth = 0.0f;
      d3d_vp.MaxDepth = 1.0f;
      video_context->RSSetViewports(1, &d3d_vp);

      D3D11_RECT scissor{0, content_y, target_w, target_h};
      video_context->RSSetScissorRects(1, &scissor);
      video_context->RSSetState(video_rs.Get());
      video_context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
      video_context->IASetInputLayout(nullptr);
      video_context->IASetPrimitiveTopology(
          D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      video_context->VSSetShader(video_vs.Get(), nullptr, 0);
      video_context->VSSetConstantBuffers(0, 1, video_cb.GetAddressOf());
      video_context->PSSetShader(video_ps.Get(), nullptr, 0);
      video_context->PSSetConstantBuffers(0, 1, video_cb.GetAddressOf());
      video_context->PSSetSamplers(0, 1, video_sampler.GetAddressOf());

      ID3D11ShaderResourceView* srvs[3] = {
          is_bgra ? nullptr : srv0,
          is_bgra ? nullptr : srv1,
          is_bgra ? srv0 : nullptr,
      };
      video_context->PSSetShaderResources(0, 3, srvs);
      video_context->Draw(4, 0);

      ID3D11ShaderResourceView* null_srvs[3] = {nullptr, nullptr, nullptr};
      video_context->PSSetShaderResources(0, 3, null_srvs);
    }

    const HRESULT present_hr = video_swapchain->Present(0, 0);
    if (FAILED(present_hr)) {
      LOG_WARN("DirectComposition video Present failed (0x{:08x})",
               static_cast<uint32_t>(present_hr));
      if (present_hr == DXGI_ERROR_DEVICE_REMOVED ||
          present_hr == DXGI_ERROR_DEVICE_RESET) {
        ReleaseVideoDeviceResources();
      }
      return false;
    }

    if (draw_video && is_new_frame) {
      const auto presented_at = VideoLatencyFrame::Clock::now();
      if (frame.timing.stats) {
        frame.timing.stats->MutableRenderStages().commits.fetch_add(
            1, std::memory_order_relaxed);
      }
      frame.timing.MarkStage(VideoFrameStage::committed, presented_at);
      frame.timing.MarkSubmitted(presented_at);

      bool should_notify_ui = false;
      {
        std::lock_guard lock(presented_mutex);
        presented_stream = frame.remote_id;
        last_presented.result = RenderResult::rendered;
        last_presented.width = frame.width;
        last_presented.height = frame.height;
        last_presented.sequence = frame.sequence;
        if (presented_timestamps.size() >= kMaxPresentedTimestamps) {
          presented_timestamps.erase(presented_timestamps.begin());
        }
        presented_timestamps.push_back(presented_at);
        if (!notified_first_frame || last_notified_w != frame.width ||
            last_notified_h != frame.height) {
          notified_first_frame = true;
          last_notified_w = frame.width;
          last_notified_h = frame.height;
          should_notify_ui = true;
        }
      }
      if (should_notify_ui) {
        NotifyUi();
      }
    }
    return true;
  }

  void VideoRenderLoop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    int consecutive_failures = 0;
    while (true) {
      QueuedFrame work_frame;
      ViewportState vp{};
      bool is_new_frame = false;
      bool have_work = false;
      {
        std::unique_lock lock(frame_mutex);
        frame_cv.wait(lock, [&] {
          return stop_thread || pending_frame.valid ||
                 (viewport_dirty && viewport.target_width > 0 &&
                  viewport.target_height > 0);
        });
        if (stop_thread) break;
        vp = viewport;
        if (pending_frame.valid) {
          work_frame = std::move(pending_frame);
          pending_frame.Reset();
          viewport_dirty = false;
          is_new_frame = true;
          have_work = true;
        } else if (viewport_dirty) {
          viewport_dirty = false;
          if (displayed_frame.valid &&
              displayed_frame.remote_id == selected_stream) {
            work_frame.remote_id = displayed_frame.remote_id;
            work_frame.native = displayed_frame.native;
            work_frame.cpu_nv12 = displayed_frame.cpu_nv12;
            work_frame.width = displayed_frame.width;
            work_frame.height = displayed_frame.height;
            work_frame.sequence = displayed_frame.sequence;
            work_frame.valid = true;
          }
          have_work = true;
        }
      }

      if (!have_work) continue;
      const bool ok = RenderFrameOnVideoThread(work_frame, vp, is_new_frame);
      if (ok) {
        consecutive_failures = 0;
      } else {
        ++consecutive_failures;
        if (consecutive_failures >= 3) {
          LOG_WARN("DirectComposition video thread failed {} consecutive "
                   "renders; requesting OpenGL fallback",
                   consecutive_failures);
          video_fallback_requested.store(true, std::memory_order_release);
          NotifyUi();
          break;
        }
      }

      if (is_new_frame) {
        // Release the previously displayed frame immediately so pooled D3D11
        // decoder textures return to D3D11VideoDecoder's round-robin pool.
        work_frame.timing = {};
        std::lock_guard lock(frame_mutex);
        if (work_frame.remote_id == selected_stream) {
          displayed_frame = std::move(work_frame);
        }
      }
    }
    ReleaseVideoDeviceResources();
  }

  void ReleaseUiInteropGl() {
    if (ui_blit_fbo != 0 && wgl.delete_framebuffers) {
      wgl.delete_framebuffers(1, &ui_blit_fbo);
      ui_blit_fbo = 0;
    }
    if (ui_dx_object && wgl_dx_device && wgl.wgl_dx_unregister_object) {
      wgl.wgl_dx_unregister_object(wgl_dx_device, ui_dx_object);
      ui_dx_object = nullptr;
    }
    if (ui_gl_tex != 0) {
      glDeleteTextures(1, &ui_gl_tex);
      ui_gl_tex = 0;
    }
    ui_interop_tex.Reset();
  }

  bool EnsureUiInteropSurface(int width, int height) {
    const int w = std::max(1, width);
    const int h = std::max(1, height);
    if (ui_width == w && ui_height == h && ui_interop_tex && ui_dx_object &&
        ui_blit_fbo != 0 && ui_swapchain) {
      return true;
    }

    ReleaseUiInteropGl();

    if (ui_swapchain) {
      if (ui_width != w || ui_height != h) {
        const HRESULT hr = ui_swapchain->ResizeBuffers(
            0, static_cast<UINT>(w), static_cast<UINT>(h), DXGI_FORMAT_UNKNOWN,
            0);
        if (FAILED(hr)) {
          LOG_WARN("DirectComposition UI ResizeBuffers({}x{}) failed (0x{:08x})",
                   w, h, static_cast<uint32_t>(hr));
          return false;
        }
      }
    } else {
      ui_swapchain = CreateCompositionSwapChain(
          ui_device.Get(), static_cast<UINT>(w), static_cast<UINT>(h), 2,
          DXGI_ALPHA_MODE_PREMULTIPLIED);
      if (!ui_swapchain) return false;
      std::lock_guard lock(dcomp_mutex);
      if (!dcomp_device || !ui_visual ||
          FAILED(ui_visual->SetContent(ui_swapchain.Get())) ||
          FAILED(dcomp_device->Commit())) {
        return false;
      }
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(w);
    td.Height = static_cast<UINT>(h);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(ui_device->CreateTexture2D(&td, nullptr, &ui_interop_tex))) {
      return false;
    }

    glGenTextures(1, &ui_gl_tex);
    if (ui_gl_tex == 0) {
      ui_interop_tex.Reset();
      return false;
    }
    ui_dx_object = wgl.wgl_dx_register_object(
        wgl_dx_device, ui_interop_tex.Get(), ui_gl_tex, GL_TEXTURE_2D,
        kWglAccessReadWriteNv);
    if (!ui_dx_object) {
      LOG_WARN("wglDXRegisterObjectNV failed for UI interop ({}x{}, err={})", w,
               h, GetLastError());
      ReleaseUiInteropGl();
      return false;
    }

    wgl.gen_framebuffers(1, &ui_blit_fbo);
    if (ui_blit_fbo == 0) {
      ReleaseUiInteropGl();
      return false;
    }

    if (!wgl.wgl_dx_lock_objects(wgl_dx_device, 1, &ui_dx_object)) {
      LOG_WARN("wglDXLockObjectsNV failed during UI FBO setup (err={})",
               GetLastError());
      ReleaseUiInteropGl();
      return false;
    }

    GLint prev_draw_fbo = 0;
    glGetIntegerv(kGlDrawFramebufferBinding, &prev_draw_fbo);
    wgl.bind_framebuffer(kGlDrawFramebuffer, ui_blit_fbo);
    wgl.framebuffer_texture_2d(kGlDrawFramebuffer, kGlColorAttachment0,
                               GL_TEXTURE_2D, ui_gl_tex, 0);
    const GLenum status = wgl.check_framebuffer_status(kGlDrawFramebuffer);
    wgl.bind_framebuffer(kGlDrawFramebuffer, static_cast<GLuint>(prev_draw_fbo));
    wgl.wgl_dx_unlock_objects(wgl_dx_device, 1, &ui_dx_object);

    if (status != kGlFramebufferComplete) {
      LOG_WARN("UI interop FBO incomplete (0x{:04x})", status);
      ReleaseUiInteropGl();
      return false;
    }

    ui_width = w;
    ui_height = h;
    return true;
  }

  void StopThreadAndReleaseDirectComp(bool gl_context_current) {
    dcomp_active.store(false, std::memory_order_release);
    ready.store(false, std::memory_order_release);

    if (render_thread.joinable()) {
      {
        std::lock_guard lock(frame_mutex);
        stop_thread = true;
      }
      frame_cv.notify_all();
      render_thread.join();
    }

    {
      std::lock_guard lock(frame_mutex);
      pending_frame.Reset();
      displayed_frame.Reset();
      stop_thread = false;
      viewport_dirty = false;
    }
    {
      std::lock_guard lock(presented_mutex);
      last_presented = {};
      presented_timestamps.clear();
      notified_first_frame = false;
      last_notified_w = 0;
      last_notified_h = 0;
    }

    ReleaseVideoDeviceResources();

    if (gl_context_current) {
      glFinish();
      ReleaseUiInteropGl();
      if (wgl_dx_device && wgl.wgl_dx_close_device) {
        wgl.wgl_dx_close_device(wgl_dx_device);
        wgl_dx_device = nullptr;
      }
    } else {
      ui_blit_fbo = 0;
      ui_gl_tex = 0;
      ui_dx_object = nullptr;
      wgl_dx_device = nullptr;
      ui_interop_tex.Reset();
    }

    {
      std::lock_guard lock(dcomp_mutex);
      if (dcomp_target) {
        dcomp_target->SetRoot(nullptr);
      }
      if (video_visual) {
        video_visual->SetContent(nullptr);
      }
      if (ui_visual) {
        ui_visual->SetContent(nullptr);
      }
      if (dcomp_device) {
        dcomp_device->Commit();
      }
      ui_visual.Reset();
      video_visual.Reset();
      root_visual.Reset();
      dcomp_target.Reset();
      dcomp_device.Reset();
    }

    ui_swapchain.Reset();
    ui_context.Reset();
    ui_device.Reset();
    ui_width = 0;
    ui_height = 0;
    hwnd = nullptr;

    if (direct_nv12_acquired) {
      ReleaseDirectNv12Preference();
      direct_nv12_acquired = false;
    }
    if (timer_period_acquired) {
      timeEndPeriod(1);
      timer_period_acquired = false;
    }
  }

  bool ActivateOpenGlFallbackOnUiThread(const char* reason, bool notify_ui) {
    LOG_WARN("DirectComposition renderer unavailable ({}); falling back to "
             "OpenGlVideoRenderer",
             reason);
    video_fallback_requested.store(false, std::memory_order_release);
    StopThreadAndReleaseDirectComp(true);
    auto gl = std::make_shared<OpenGlVideoRenderer>();
    std::string stream_id;
    {
      std::lock_guard lock(frame_mutex);
      stream_id = selected_stream;
    }
    if (!stream_id.empty()) {
      gl->SetSelectedStream(stream_id);
    }
    const bool ok = gl->Setup();
    {
      std::lock_guard lock(fallback_mutex);
      fallback_opengl = std::move(gl);
    }
    ready.store(ok, std::memory_order_release);
    if (notify_ui) {
      NotifyUi();
    }
    return ok;
  }
};

WindowsD3D11VideoRenderer::WindowsD3D11VideoRenderer()
    : impl_(std::make_unique<Impl>()) {}

WindowsD3D11VideoRenderer::~WindowsD3D11VideoRenderer() {
  ClearUiNotify();
  impl_->StopThreadAndReleaseDirectComp(false);
  std::lock_guard lock(impl_->fallback_mutex);
  impl_->fallback_opengl.reset();
}

bool WindowsD3D11VideoRenderer::Setup(void* native_hwnd,
                                      UiNotifyCallback ui_notify) {
  Teardown();
  {
    std::lock_guard lock(impl_->ui_notify_mutex);
    impl_->ui_notify = std::move(ui_notify);
  }

  const auto start_opengl_fallback = [&](const char* reason) -> bool {
    return impl_->ActivateOpenGlFallbackOnUiThread(reason, false);
  };

  if (EnvDisabled("FARLINK_WINDOWS_DCOMP")) {
    return start_opengl_fallback("disabled by FARLINK_WINDOWS_DCOMP=0");
  }

  HWND hwnd = static_cast<HWND>(native_hwnd);
  if (!hwnd || !IsWindow(hwnd)) {
    return start_opengl_fallback("invalid HWND");
  }

  GLint alpha_bits = 0;
  glGetIntegerv(GL_ALPHA_BITS, &alpha_bits);
  if (alpha_bits < 8) {
    return start_opengl_fallback("WGL framebuffer alpha_bits < 8");
  }

  if (!impl_->wgl.Load()) {
    return start_opengl_fallback("missing WGL_NV_DX_interop2 / FBO entry points");
  }
  if (impl_->wgl.wgl_swap_interval) {
    impl_->wgl.wgl_swap_interval(0);
  }

  if (!CompileShaders(&impl_->vs_blob, &impl_->ps_blob)) {
    return start_opengl_fallback("HLSL shader compilation failed");
  }

  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1,
                                      D3D_FEATURE_LEVEL_11_0};
  D3D_FEATURE_LEVEL got_level = D3D_FEATURE_LEVEL_11_0;
  HRESULT hr = D3D11CreateDevice(
      nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
      static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
      &impl_->ui_device, &got_level, &impl_->ui_context);
  if (FAILED(hr) || !impl_->ui_device || !impl_->ui_context) {
    return start_opengl_fallback("D3D11CreateDevice failed");
  }

  ComPtr<ID3D10Multithread> mt;
  if (SUCCEEDED(impl_->ui_device.As(&mt)) && mt) {
    mt->SetMultithreadProtected(TRUE);
  }

  impl_->wgl_dx_device = impl_->wgl.wgl_dx_open_device(impl_->ui_device.Get());
  if (!impl_->wgl_dx_device) {
    return start_opengl_fallback("wglDXOpenDeviceNV failed");
  }

  // Device-agnostic DirectComposition device allows binding swapchains from
  // both ui_device (UI overlay) and D3D11VideoDecoder's independent device
  // (zero-copy 4K NV12 video) onto the same HWND.
  hr = DCompositionCreateDevice(nullptr, IID_PPV_ARGS(&impl_->dcomp_device));
  if (FAILED(hr) || !impl_->dcomp_device) {
    return start_opengl_fallback("DCompositionCreateDevice failed");
  }

  hr = impl_->dcomp_device->CreateTargetForHwnd(hwnd, TRUE, &impl_->dcomp_target);
  if (FAILED(hr) || !impl_->dcomp_target) {
    return start_opengl_fallback("CreateTargetForHwnd failed");
  }

  if (FAILED(impl_->dcomp_device->CreateVisual(&impl_->root_visual)) ||
      FAILED(impl_->dcomp_device->CreateVisual(&impl_->video_visual)) ||
      FAILED(impl_->dcomp_device->CreateVisual(&impl_->ui_visual)) ||
      FAILED(impl_->root_visual->AddVisual(impl_->video_visual.Get(), FALSE,
                                           nullptr)) ||
      FAILED(impl_->root_visual->AddVisual(impl_->ui_visual.Get(), TRUE,
                                           impl_->video_visual.Get())) ||
      FAILED(impl_->dcomp_target->SetRoot(impl_->root_visual.Get()))) {
    return start_opengl_fallback("DirectComposition visual tree setup failed");
  }

  RECT rc{};
  GetClientRect(hwnd, &rc);
  const int init_w = std::max(1, static_cast<int>(rc.right - rc.left));
  const int init_h = std::max(1, static_cast<int>(rc.bottom - rc.top));

  if (!impl_->EnsureUiInteropSurface(init_w, init_h)) {
    return start_opengl_fallback("UI interop swapchain setup failed");
  }

  if (FAILED(impl_->dcomp_device->Commit())) {
    return start_opengl_fallback("DirectComposition initial Commit failed");
  }

  impl_->hwnd = hwnd;
  {
    std::lock_guard lock(impl_->fallback_mutex);
    impl_->fallback_opengl.reset();
  }

  if (!impl_->timer_period_acquired) {
    if (timeBeginPeriod(1) == TIMERR_NOERROR) {
      impl_->timer_period_acquired = true;
    }
  }
  if (!impl_->direct_nv12_acquired) {
    AcquireDirectNv12Preference();
    impl_->direct_nv12_acquired = true;
  }

  {
    std::lock_guard lock(impl_->frame_mutex);
    impl_->viewport.target_width = init_w;
    impl_->viewport.target_height = init_h;
    impl_->viewport_dirty = true;
    impl_->stop_thread = false;
  }

  impl_->video_fallback_requested.store(false, std::memory_order_release);
  impl_->dcomp_active.store(true, std::memory_order_release);
  impl_->ready.store(true, std::memory_order_release);
  impl_->render_thread = std::thread([impl = impl_.get()] {
    impl->VideoRenderLoop();
  });

  LOG_INFO("DirectComposition dual-visual zero-copy video renderer initialized "
           "(hwnd={}, {}x{}, wgl_alpha_bits={})",
           reinterpret_cast<uintptr_t>(hwnd), init_w, init_h, alpha_bits);
  return true;
}

void WindowsD3D11VideoRenderer::ClearUiNotify() {
  std::lock_guard lock(impl_->ui_notify_mutex);
  impl_->ui_notify = {};
}

void WindowsD3D11VideoRenderer::Teardown() {
  ClearUiNotify();
  std::shared_ptr<OpenGlVideoRenderer> gl;
  {
    std::lock_guard lock(impl_->fallback_mutex);
    gl = std::move(impl_->fallback_opengl);
  }
  if (gl) {
    gl->Teardown();
  }
  impl_->video_fallback_requested.store(false, std::memory_order_release);
  impl_->StopThreadAndReleaseDirectComp(true);
}

bool WindowsD3D11VideoRenderer::IsDirectCompositionActive() const {
  return impl_->dcomp_active.load(std::memory_order_acquire);
}

bool WindowsD3D11VideoRenderer::IsReady() const {
  if (auto gl = impl_->AcquireFallback()) {
    return gl->IsReady();
  }
  return impl_->ready.load(std::memory_order_acquire);
}

bool WindowsD3D11VideoRenderer::IsActive() const { return IsReady(); }

bool WindowsD3D11VideoRenderer::PresentsIndependently() const {
  return IsDirectCompositionActive();
}

bool WindowsD3D11VideoRenderer::SetSelectedStream(std::string remote_id) {
  if (auto gl = impl_->AcquireFallback()) {
    return gl->SetSelectedStream(std::move(remote_id));
  }
  bool changed = false;
  {
    std::lock_guard lock(impl_->frame_mutex);
    if (impl_->selected_stream != remote_id) {
      impl_->selected_stream = std::move(remote_id);
      if (impl_->pending_frame.valid &&
          impl_->pending_frame.remote_id != impl_->selected_stream) {
        impl_->pending_frame.Reset();
      }
      if (impl_->selected_stream.empty()) {
        impl_->displayed_frame.Reset();
      }
      impl_->viewport_dirty = true;
      changed = true;
    }
  }
  if (changed) {
    {
      std::lock_guard lock(impl_->presented_mutex);
      impl_->notified_first_frame = false;
      impl_->last_notified_w = 0;
      impl_->last_notified_h = 0;
      impl_->last_presented = {};
      impl_->presented_timestamps.clear();
    }
    impl_->frame_cv.notify_one();
  }
  return changed;
}

void WindowsD3D11VideoRenderer::DiscardStream(std::string_view remote_id) {
  if (auto gl = impl_->AcquireFallback()) {
    gl->DiscardStream(remote_id);
    return;
  }
  {
    std::lock_guard lock(impl_->frame_mutex);
    if (impl_->pending_frame.remote_id == remote_id) {
      impl_->pending_frame.Reset();
    }
    if (impl_->displayed_frame.remote_id == remote_id) {
      impl_->displayed_frame.Reset();
    }
    if (impl_->selected_stream == remote_id) {
      impl_->selected_stream.clear();
      impl_->viewport_dirty = true;
    }
  }
  {
    std::lock_guard lock(impl_->presented_mutex);
    if (impl_->presented_stream == remote_id) {
      impl_->presented_stream.clear();
      impl_->last_presented = {};
      impl_->presented_timestamps.clear();
      impl_->notified_first_frame = false;
    }
  }
  impl_->frame_cv.notify_one();
}

VideoRenderer::SubmitResult WindowsD3D11VideoRenderer::SubmitNv12(
    std::string_view remote_id, const uint8_t* data, size_t size, int width,
    int height, VideoLatencyFrame timing) {
  if (auto gl = impl_->AcquireFallback()) {
    return gl->SubmitNv12(remote_id, data, size, width, height,
                          std::move(timing));
  }
  if (!IsDirectCompositionActive()) {
    return SubmitResult::failed;
  }
  if (!data || width <= 0 || height <= 0 || (width & 1) != 0 ||
      (height & 1) != 0) {
    return SubmitResult::failed;
  }
  const size_t required = static_cast<size_t>(width) * height * 3U / 2U;
  if (size < required) {
    return SubmitResult::failed;
  }

  auto copy = std::make_shared<const std::vector<uint8_t>>(data, data + required);
  {
    std::lock_guard lock(impl_->frame_mutex);
    if (impl_->selected_stream != remote_id) {
      return SubmitResult::not_selected;
    }
    if (impl_->pending_frame.valid) {
      impl_->pending_frame.timing.MarkStage(VideoFrameStage::replaced);
    }
    timing.MarkStage(VideoFrameStage::accepted);
    impl_->pending_frame.remote_id.assign(remote_id);
    impl_->pending_frame.native.Reset();
    impl_->pending_frame.cpu_nv12 = std::move(copy);
    impl_->pending_frame.width = width;
    impl_->pending_frame.height = height;
    impl_->pending_frame.sequence = impl_->next_sequence++;
    impl_->pending_frame.timing = std::move(timing);
    impl_->pending_frame.valid = true;
  }
  impl_->frame_cv.notify_one();
  return SubmitResult::submitted;
}

VideoRenderer::SubmitResult WindowsD3D11VideoRenderer::SubmitCachedNv12(
    std::string_view remote_id, const uint8_t* data, size_t size, int width,
    int height, VideoLatencyFrame timing) {
  if (auto gl = impl_->AcquireFallback()) {
    return gl->SubmitCachedNv12(remote_id, data, size, width, height,
                                std::move(timing));
  }
  if (!IsDirectCompositionActive()) {
    return SubmitResult::failed;
  }
  {
    std::lock_guard lock(impl_->frame_mutex);
    if (impl_->selected_stream != remote_id) {
      return SubmitResult::not_selected;
    }
    if (impl_->pending_frame.valid || impl_->displayed_frame.valid) {
      return SubmitResult::dropped;
    }
  }
  return SubmitNv12(remote_id, data, size, width, height, std::move(timing));
}

VideoRenderer::SubmitResult WindowsD3D11VideoRenderer::SubmitNativeFrame(
    std::string_view remote_id, const MiniRtcNativeVideoFrame& frame,
    VideoLatencyFrame timing) {
  if (auto gl = impl_->AcquireFallback()) {
    return gl->SubmitNativeFrame(remote_id, frame, std::move(timing));
  }
  if (!IsDirectCompositionActive()) {
    return SubmitResult::failed;
  }
  const MiniRtcNativeVideoFrame* validated = GetOpenGlNativeFrame(frame);
  if (!validated) {
    return SubmitResult::failed;
  }
  if (validated->type != MiniRtcNativeVideoFrameD3D11Nv12Texture &&
      validated->type != MiniRtcNativeVideoFrameD3D11Bgra) {
    return SubmitResult::failed;
  }

  NativeVideoFrameRef retained(validated);
  if (!retained) {
    return SubmitResult::failed;
  }

  {
    std::lock_guard lock(impl_->frame_mutex);
    if (impl_->selected_stream != remote_id) {
      return SubmitResult::not_selected;
    }
    if (impl_->pending_frame.valid) {
      impl_->pending_frame.timing.MarkStage(VideoFrameStage::replaced);
    }
    timing.MarkStage(VideoFrameStage::accepted);
    impl_->pending_frame.remote_id.assign(remote_id);
    impl_->pending_frame.native = std::move(retained);
    impl_->pending_frame.cpu_nv12.reset();
    impl_->pending_frame.width = static_cast<int>(validated->width);
    impl_->pending_frame.height = static_cast<int>(validated->height);
    impl_->pending_frame.sequence = impl_->next_sequence++;
    impl_->pending_frame.timing = std::move(timing);
    impl_->pending_frame.valid = true;
  }
  impl_->frame_cv.notify_one();
  return SubmitResult::submitted;
}

bool WindowsD3D11VideoRenderer::CopyLatestNv12(
    std::string_view remote_id, std::vector<unsigned char>* output, int* width,
    int* height) const {
  if (auto gl = impl_->AcquireFallback()) {
    return gl->CopyLatestNv12(remote_id, output, width, height);
  }
  if (!output || !width || !height) {
    return false;
  }

  NativeVideoFrameRef native;
  D3D11CpuFrame cpu_snapshot;
  int frame_w = 0;
  int frame_h = 0;
  {
    std::lock_guard lock(impl_->frame_mutex);
    const QueuedFrame* src = nullptr;
    if (impl_->displayed_frame.valid &&
        impl_->displayed_frame.remote_id == remote_id) {
      src = &impl_->displayed_frame;
    } else if (impl_->pending_frame.valid &&
               impl_->pending_frame.remote_id == remote_id) {
      src = &impl_->pending_frame;
    }
    if (!src || src->width <= 0 || src->height <= 0) {
      return false;
    }
    frame_w = src->width;
    frame_h = src->height;
    if (src->native) {
      native = src->native;
    } else {
      cpu_snapshot = src->cpu_nv12;
    }
  }

  const size_t required = static_cast<size_t>(frame_w) * frame_h * 3U / 2U;
  if (native) {
    const auto* nf = native.Get();
    if (!nf || !nf->copy_to_nv12) return false;
    output->resize(required);
    if (nf->copy_to_nv12(nf->owner, output->data(), output->size()) != 0) {
      output->clear();
      return false;
    }
    *width = frame_w;
    *height = frame_h;
    return true;
  }

  if (!cpu_snapshot || cpu_snapshot->size() < required) {
    return false;
  }
  output->assign(cpu_snapshot->begin(),
                 cpu_snapshot->begin() + static_cast<ptrdiff_t>(required));
  *width = frame_w;
  *height = frame_h;
  return true;
}

void WindowsD3D11VideoRenderer::UpdateViewport(int target_width,
                                               int target_height,
                                               int top_inset_pixels, float zoom,
                                               int pan_x, int pan_y) {
  if (!IsDirectCompositionActive()) return;
  if (target_width <= 0 || target_height <= 0) return;

  ViewportState next{target_width, target_height, top_inset_pixels,
                     zoom, pan_x, pan_y};
  bool notify = false;
  {
    std::lock_guard lock(impl_->frame_mutex);
    if (!(impl_->viewport == next)) {
      impl_->viewport = next;
      impl_->viewport_dirty = true;
      notify = true;
    }
  }
  if (notify) {
    impl_->frame_cv.notify_one();
  }
}

VideoRenderer::RenderOutcome WindowsD3D11VideoRenderer::OnBeforeRendering(
    std::string_view remote_id, int target_width, int target_height,
    int top_inset_pixels, int corner_radius_pixels, float zoom, int pan_x,
    int pan_y) {
  if (impl_->video_fallback_requested.exchange(false,
                                               std::memory_order_acq_rel)) {
    impl_->ActivateOpenGlFallbackOnUiThread("video thread render failure",
                                            true);
  }
  if (auto gl = impl_->AcquireFallback()) {
    return gl->RenderLatest(remote_id, target_width, target_height,
                            top_inset_pixels, corner_radius_pixels, zoom, pan_x,
                            pan_y);
  }
  if (!IsDirectCompositionActive()) {
    return {};
  }

  // Clear Slint's default framebuffer to transparent black (alpha=0) before
  // FemtoVG paints the UI overlay (titlebar, HUD pill, Control Center, dialogs)
  // so video_visual shines cleanly through transparent regions.
  GLboolean prev_scissor = glIsEnabled(GL_SCISSOR_TEST);
  GLboolean prev_mask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
  GLfloat prev_clear[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  GLint prev_draw_fbo = 0;
  glGetBooleanv(GL_COLOR_WRITEMASK, prev_mask);
  glGetFloatv(GL_COLOR_CLEAR_VALUE, prev_clear);
  glGetIntegerv(kGlDrawFramebufferBinding, &prev_draw_fbo);

  impl_->wgl.bind_framebuffer(kGlDrawFramebuffer, 0);
  glDisable(GL_SCISSOR_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
  glClear(GL_COLOR_BUFFER_BIT);

  glClearColor(prev_clear[0], prev_clear[1], prev_clear[2], prev_clear[3]);
  glColorMask(prev_mask[0], prev_mask[1], prev_mask[2], prev_mask[3]);
  if (prev_scissor) glEnable(GL_SCISSOR_TEST);
  impl_->wgl.bind_framebuffer(kGlDrawFramebuffer,
                              static_cast<GLuint>(prev_draw_fbo));

  UpdateViewport(target_width, target_height, top_inset_pixels, zoom, pan_x,
                 pan_y);

  RenderOutcome out;
  {
    std::lock_guard lock(impl_->presented_mutex);
    if (impl_->presented_stream == remote_id) {
      out = impl_->last_presented;
    }
  }
  if (out.result == RenderResult::failed) {
    out.result = RenderResult::idle;
  }
  return out;
}

void WindowsD3D11VideoRenderer::OnAfterRendering(int target_width,
                                                 int target_height) {
  if (!IsDirectCompositionActive() || target_width <= 0 || target_height <= 0) {
    return;
  }
  if (!impl_->EnsureUiInteropSurface(target_width, target_height)) {
    impl_->ActivateOpenGlFallbackOnUiThread("EnsureUiInteropSurface failed",
                                            true);
    return;
  }

  if (!impl_->wgl.wgl_dx_lock_objects(impl_->wgl_dx_device, 1,
                                      &impl_->ui_dx_object)) {
    LOG_WARN("DirectComposition UI wglDXLockObjectsNV failed (err={})",
             GetLastError());
    impl_->ActivateOpenGlFallbackOnUiThread("wglDXLockObjectsNV failed", true);
    return;
  }

  GLboolean prev_scissor = glIsEnabled(GL_SCISSOR_TEST);
  GLint prev_read_fbo = 0;
  GLint prev_draw_fbo = 0;
  glGetIntegerv(kGlReadFramebufferBinding, &prev_read_fbo);
  glGetIntegerv(kGlDrawFramebufferBinding, &prev_draw_fbo);

  glDisable(GL_SCISSOR_TEST);
  impl_->wgl.bind_framebuffer(kGlReadFramebuffer, 0);
  impl_->wgl.bind_framebuffer(kGlDrawFramebuffer, impl_->ui_blit_fbo);
  // Flip Y: OpenGL FBO 0 origin is bottom-left; D3D11 texture origin is top-left.
  impl_->wgl.blit_framebuffer(0, 0, target_width, target_height, 0,
                              target_height, target_width, 0,
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
  glFlush();

  impl_->wgl.bind_framebuffer(kGlReadFramebuffer,
                              static_cast<GLuint>(prev_read_fbo));
  impl_->wgl.bind_framebuffer(kGlDrawFramebuffer,
                              static_cast<GLuint>(prev_draw_fbo));
  if (prev_scissor) glEnable(GL_SCISSOR_TEST);

  if (!impl_->wgl.wgl_dx_unlock_objects(impl_->wgl_dx_device, 1,
                                        &impl_->ui_dx_object)) {
    LOG_WARN("DirectComposition UI wglDXUnlockObjectsNV failed (err={})",
             GetLastError());
    impl_->ActivateOpenGlFallbackOnUiThread("wglDXUnlockObjectsNV failed",
                                            true);
    return;
  }

  ComPtr<ID3D11Texture2D> ui_bb;
  const HRESULT bb_hr = impl_->ui_swapchain->GetBuffer(0, IID_PPV_ARGS(&ui_bb));
  if (FAILED(bb_hr) || !ui_bb) {
    LOG_WARN("DirectComposition UI GetBuffer failed (0x{:08x})",
             static_cast<uint32_t>(bb_hr));
    impl_->ActivateOpenGlFallbackOnUiThread("DirectComposition UI GetBuffer failed",
                                            true);
    return;
  }
  impl_->ui_context->CopyResource(ui_bb.Get(), impl_->ui_interop_tex.Get());
  const HRESULT present_hr = impl_->ui_swapchain->Present(0, 0);
  if (FAILED(present_hr)) {
    LOG_WARN("DirectComposition UI Present failed (0x{:08x})",
             static_cast<uint32_t>(present_hr));
    impl_->ActivateOpenGlFallbackOnUiThread("DirectComposition UI Present failed",
                                            true);
    return;
  }
}

uint64_t WindowsD3D11VideoRenderer::PendingFrameSequence(
    std::string_view remote_id) const {
  if (auto gl = impl_->AcquireFallback()) {
    return gl->PendingFrameSequence(remote_id);
  }
  return 0;
}

VideoRenderer::RenderOutcome WindowsD3D11VideoRenderer::TakePresentedState(
    std::string_view remote_id,
    std::vector<std::chrono::steady_clock::time_point>* timestamps_out) {
  RenderOutcome out;
  std::lock_guard lock(impl_->presented_mutex);
  if (impl_->presented_stream == remote_id) {
    out = impl_->last_presented;
    if (timestamps_out && !impl_->presented_timestamps.empty()) {
      timestamps_out->insert(timestamps_out->end(),
                             impl_->presented_timestamps.begin(),
                             impl_->presented_timestamps.end());
      impl_->presented_timestamps.clear();
    }
  }
  return out;
}

}  // namespace crossdesk
