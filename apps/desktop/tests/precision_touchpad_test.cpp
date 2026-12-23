#include <cstdio>
#include <cstdlib>
#include <nlohmann/json.hpp>

#include "platform/windows/virtual_touchpad/driver/descriptor.h"
#include "platform/windows/virtual_touchpad/hid_frame.h"

#ifdef _WIN32
#include "platform/windows/input/synthetic_touchpad.h"
#endif

using namespace crossdesk::trackpad;
using Json = nlohmann::json;
#define CHECK(expr)                                           \
  do {                                                        \
    if (!(expr)) {                                            \
      std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); \
      std::exit(1);                                           \
    }                                                         \
  } while (false)

// Verify actual HID bit counts, including padding, against service packets.
static void Descriptor() {
  int bytes[16][3]{};
  int report = 0, bits = 0, count = 0, depth = 0, collections = 0;
  for (size_t i = 0; i < sizeof(kDescriptor);) {
    const int key = kDescriptor[i++];
    const size_t len = (key & 3) == 3 ? 4 : key & 3;
    CHECK(i + len <= sizeof(kDescriptor));
    int value = 0;
    for (size_t j = 0; j < len; ++j) value |= int(kDescriptor[i++]) << (8 * j);
    switch (key & 0xfc) {
      case 0xa0:
        if (depth++ == 0) ++collections;
        break;
      case 0xc0:
        CHECK(--depth >= 0);
        break;
      case 0x84:
        report = value;
        CHECK(value > 0 && value < 16);
        break;
      case 0x74:
        bits = value;
        break;
      case 0x94:
        count = value;
        break;
      case 0x80:
        bytes[report][0] += bits * count;
        break;
      case 0x90:
        bytes[report][1] += bits * count;
        break;
      case 0xb0:
        bytes[report][2] += bits * count;
        break;
    }
  }
  CHECK(depth == 0 && collections == 4);
  CHECK(bytes[PAD_INPUT][0] == 8 * (PAD_BYTES - 1));
  CHECK(bytes[PAD_CONTROL][1] == 8 * (PAD_BYTES - 1));
  CHECK(bytes[PAD_MOUSE][0] == 24 && bytes[PAD_CERT][2] == 256 * 8);
  for (int id : {PAD_MODE, PAD_CAPS, PAD_SWITCH, PAD_STATUS})
    CHECK(bytes[id][2] == 8);
}
int main() {
  Descriptor();
  Frame tap;
  CHECK(Parse(Json::parse(R"({"phase":4,"points":[[1,1,2],[3,3,4],[0,0,4]]})"),
              tap));
  CHECK(tap.phase == Frame::multi_tap && tap.points[3].active);
  CHECK(!Parse(Json::parse(R"({"phase":5,"points":[]})"), tap));
  Frame begin, update, finish;
  auto good = Json::parse(R"({"phase":0,"points":[[4,12999,7999],[0,0,100]]})");
  CHECK(Parse(good, begin));
  CHECK(Parse(Json::parse(R"({"phase":1,"points":[[0,6,100],[3,23,42]]})"),
              update));
  CHECK(Parse(Json::parse(R"({"phase":2,"points":[]})"), finish));
#ifdef _WIN32
  // Verify User32 packets without creating a device on CI.
  POINTER_TYPE_INFO pointers[kMax]{};
  CHECK(SyntheticPad::Pack(begin.points, update.points, 33, pointers) == 3);
  const auto& active = pointers[0].touchInfo.pointerInfo;
  CHECK(pointers[0].type == PT_TOUCHPAD && active.pointerId == 0 &&
        active.dwTime == 33 && active.ptHimetricLocation.x == 6 &&
        active.pointerFlags == (POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT |
                                POINTER_FLAG_CONFIDENCE));
  const auto& lifted = pointers[2].touchInfo.pointerInfo;
  CHECK(lifted.pointerId == 4 && lifted.pointerFlags == POINTER_FLAG_CONFIDENCE &&
        lifted.dwTime == 33 && lifted.ptHimetricLocation.x == 12999 &&
        lifted.ptHimetricLocation.y == 7999);
#endif
  auto down = Encode({}, begin.points, 65535);
  CHECK(ValidPadReport(down.data()) && down[PAD_COUNT] == 2 &&
        down[PAD_SCAN] == 255 && down[PAD_SCAN + 1] == 255);
  CHECK(down[1] == 3 && down[6] == 19);
  auto move = Encode(begin.points, update.points, 0);
  CHECK(ValidPadReport(move.data()) && move[PAD_COUNT] == 3 && move[1] == 3 &&
        move[6] == 15 && move[11] == 17);
  CHECK(move[12] + 256 * move[13] == 12999 &&
        move[14] + 256 * move[15] == 7999);
  auto lift = Encode(update.points, finish.points, 10);
  CHECK(ValidPadReport(lift.data()) && lift[PAD_COUNT] == 2 && lift[1] == 1 &&
        lift[6] == 13);
  move[6] = 3;
  CHECK(!ValidPadReport(move.data()));
  lift[PAD_COUNT + 1] = 1;
  CHECK(!ValidPadReport(lift.data()));
  for (const char* bad :
       {"null", "[]", "[[0,0,0]]", "[[1,1,1],[1,2,3]]", "[[0,1,2],[5,0,0]]",
        "[[0,-1,4],[2,3,4]]", "[[0,1,8000],[4,1,2]]", "[[0,13000,2],[1,1,1]]",
        "[[0,0,1],[1,0.25,1]]",
        "[[0,1,1],[1,2,2],[2,3,3],[3,4,4],[4,5,5],[5,6,6]]",
        "[[0,1,2],[18446744073709551615,3,4]]"}) {
    auto packet = good;
    packet["points"] = Json::parse(bad);
    CHECK(!Parse(packet, finish));
  }
  for (const char* bad :
       {"null", "-1", "4", "1.2", "2", "3", "18446744073709551615"}) {
    auto packet = good;
    packet["phase"] = Json::parse(bad);
    CHECK(!Parse(packet, finish));
  }
  puts("Precision touchpad frames, bounds, lifts and HID layouts passed");
}
