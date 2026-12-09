#ifndef CROSSDESK_CAPTURED_DISPLAY_SLOT_H_
#define CROSSDESK_CAPTURED_DISPLAY_SLOT_H_

#include <cstddef>
#include <optional>

namespace crossdesk {

// Equivalent to ResolveDisplayStreamId's registered-alias, selected-slot,
// single-display fallback order, with a validated numeric slot as the result.
inline std::optional<std::size_t> ResolveCapturedDisplaySlot(
    std::optional<std::size_t> alias, std::size_t display_count,
    int selected_slot) {
  if (alias && *alias < display_count) return alias;
  if (selected_slot >= 0 &&
      static_cast<std::size_t>(selected_slot) < display_count) {
    return static_cast<std::size_t>(selected_slot);
  }
  if (display_count == 1) return 0;
  return std::nullopt;
}

}  // namespace crossdesk

#endif  // CROSSDESK_CAPTURED_DISPLAY_SLOT_H_
