#include <memory>

#if defined(_WIN32)
#include "platform/windows/gui/d3d11_video_renderer.h"
#else
#include "platform/common/gui/opengl_video_renderer.h"
#endif
#include "platform/video_renderer.h"
namespace crossdesk {

std::unique_ptr<VideoRenderer> CreateVideoRenderer() {
#if defined(_WIN32)
  return std::make_unique<WindowsD3D11VideoRenderer>();
#else
  return std::make_unique<OpenGlVideoRenderer>();
#endif
}

}  // namespace crossdesk
