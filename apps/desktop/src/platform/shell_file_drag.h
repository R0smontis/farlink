#ifndef CROSSDESK_PLATFORM_SHELL_FILE_DRAG_H_
#define CROSSDESK_PLATFORM_SHELL_FILE_DRAG_H_

#include <algorithm>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace crossdesk::shell_drag {

// Global desktop coordinates, in the capture backend's native top-left space.
struct Point { double x, y; };

struct DisplayBounds {
  int left = 0, top = 0, right = 0, bottom = 0;
  bool Resolve(float x, float y, Point& point) const {
    if (!(x >= 0 && x <= 1 && y >= 0 && y <= 1) || right <= left || bottom <= top) return false;
    point.x = (std::min)(left + x * (double(right) - left), double(right - 1));
    point.y = (std::min)(top + y * (double(bottom) - top), double(bottom - 1));
    return true;
  }
};
// ReleasedInside is an export completion only. It preserves ordinary remote input.
enum class Operation { Cancel, Copy, Move, ReleasedInside };

struct DropCallbacks {
  // Logical coordinates in the native client view, including any title bar.
  std::function<bool(float, float)> accepts;
  std::function<void(std::vector<std::string>, float, float, Operation)> dropped;
  bool chinese;
  std::function<bool()> can_choose_move;
  bool passive_secondary_drags = true;
};

class DropTarget {
 public:
  virtual ~DropTarget() = default;
  virtual void ArmExport(bool secondary, std::function<void()> left_stream,
                         std::function<void(std::string, Operation)> finished) = 0;
  virtual void CancelExport() = 0;
};

std::unique_ptr<DropTarget> InstallDropTarget(void* native_view, DropCallbacks callbacks);
std::vector<std::string> FilesAt(Point point);
std::string DirectoryAt(Point point);

}  // namespace crossdesk::shell_drag

#endif
