/*
Compare the numeric Windows frame route with the original wire-ID fallback.
c++ -std=c++17 -Wall -Wextra -Werror -pedantic \
  -I apps/desktop/src/platform/windows/screen_capturer -I libs/wire/include \
  apps/desktop/tests/windows_capture_display_slot_test.cpp -o /tmp/windows-frame-route
/tmp/windows-frame-route
*/

#include <cstdlib>
#include <iostream>

#include "captured_display_slot.h"
#include "display_stream_id.h"

int main() {
  using crossdesk::MakeDisplayStreamId;
  using crossdesk::ResolveCapturedDisplaySlot;
  using crossdesk::ResolveDisplayStreamId;
  int compared = 0;
  for (size_t count = 0; count <= 16; ++count) {
    for (int alias = -1; alias <= 18; ++alias) {
      std::optional<size_t> known_slot;
      if (alias >= 0) known_slot = static_cast<size_t>(alias);
      const auto reported_id = known_slot ? MakeDisplayStreamId(*known_slot) : "";
      for (int selected = -1; selected <= 18; ++selected) {
        ++compared;
        const auto slot = ResolveCapturedDisplaySlot(known_slot, count, selected);
        const auto wire = slot ? MakeDisplayStreamId(*slot) : "";
        if (wire != ResolveDisplayStreamId(reported_id.c_str(), count, selected)) {
          std::cerr << "Route mismatch: count=" << count << " alias=" << alias
                    << " selected=" << selected << '\n';
          return EXIT_FAILURE;
        }
      }
    }
  }
  std::cout << "Display route fallback matches " << compared << " cases\n";
}
