#ifndef _WGC_SESSION_H_
#define _WGC_SESSION_H_

#include <Windows.h>

namespace crossdesk {

class WgcSession {
 public:
  struct wgc_session_frame {
    unsigned int width;
    unsigned int height;
    unsigned int row_pitch;

    const unsigned char* data;
    bool cursor_captured;
    bool hdr10 = false;
    bool hdr_source = false;
  };

  class wgc_session_observer {
   public:
    virtual ~wgc_session_observer() {}
    virtual void OnFrame(const wgc_session_frame& frame, int id) = 0;
    virtual bool WantsHdr10() const = 0;
    virtual bool DesktopHdrMapping() const = 0;
  };

 public:
  virtual int Initialize(HWND hwnd) = 0;
  virtual int Initialize(HMONITOR hmonitor) = 0;

  virtual void RegisterObserver(wgc_session_observer* observer) = 0;

  virtual int Start(bool show_cursor) = 0;
  virtual int Stop() = 0;

  virtual int Pause() = 0;
  virtual int Resume() = 0;

  virtual void SetMaxFrameRate(int /*fps*/) {}

  virtual ~WgcSession() {};
};
}  // namespace crossdesk
#endif
