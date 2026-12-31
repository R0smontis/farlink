// SPDX-License-Identifier: GPL-3.0-only
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <iostream>
#include "platform/windows/clipboard_dib.h"

using Bytes = std::vector<uint8_t>;

static void Word(Bytes& data, size_t offset, uint32_t value) {
  for (unsigned i = 0; i != 4; ++i) data.at(offset + i) = uint8_t(value >> (i * 8));
}

static Bytes Bitmap(int header, int width, int height, int bpp, unsigned compression) {
  Bytes dib(header);
  Word(dib, 0, header);
  Word(dib, 4, width);
  Word(dib, 8, height);
  Word(dib, 12, 1 | unsigned(bpp) << 16);
  Word(dib, 16, compression);
  return dib;
}

int main() {
  using namespace crossdesk::clipboard_dib;
  // 40-byte BI_BITFIELDS header and external masks as published by PixPin.
  auto dib = Bitmap(40, 2, 2, 32, 3);
  dib.resize(52);
  Word(dib, 40, 0xff0000);
  Word(dib, 44, 0xff00);
  Word(dib, 48, 0xff);
  dib.insert(dib.end(), {1,2,3,0, 4,5,6,0, 7,8,9,0, 10,11,12,0});
  const auto decode = [](const Bytes& b) { return Decode(b.data(), b.size()); };
  auto img = decode(dib);
  assert(img && img->width == 2 && img->height == 2);
  assert((img->bgra == Bytes{7,8,9,255, 10,11,12,255, 1,2,3,255, 4,5,6,255}));
  for (size_t n = 0; n < dib.size(); ++n) assert(!Decode(dib.data(), n));
  Word(dib, 8, 0x80000000u);
  assert(!decode(dib));
  Word(dib, 8, -2);
  Word(dib, 40, 0xff);
  assert(!decode(dib));  // overlapping masks
  Word(dib, 48, 0xff0000);
  assert(decode(dib)->bgra[0] == 3);
  Word(dib, 32, 0xffffffffu);
  assert(!decode(dib));
  Word(dib, 32, 0);
  Word(dib, 4, 3840);
  Word(dib, 8, 2064);
  dib.resize(52 + size_t(3840) * 2064 * 4);
  const auto large = decode(dib);
  assert(large && large->bgra.size() == dib.size() - 52 && large->bgra.back() == 255);
  Word(dib, 4, 32768);
  Word(dib, 8, 32768);
  assert(!decode(dib));

  auto v5 = Bitmap(124, 1, -1, 32, 3);
  Word(v5, 40, 0xff0000);
  Word(v5, 44, 0xff00);
  Word(v5, 48, 0xff);
  Word(v5, 52, 0xff000000);
  v5.insert(v5.end(), {1,2,3,0});
  assert((decode(v5)->bgra == Bytes{1,2,3,0}));  // explicit transparent alpha
  Word(v5, 112, 124);
  Word(v5, 116, 4);
  assert(!decode(v5));
  auto rgb = Bitmap(40, 1, 1, 32, 0);
  rgb.insert(rgb.end(), {1,2,3,0});
  assert((decode(rgb)->bgra == Bytes{1,2,3,255}));
  rgb.back() = 128;
  assert(decode(rgb)->bgra[3] == 128);
  auto padded = Bitmap(40, 1, -2, 24, 0);
  padded.insert(padded.end(), {15,16,17,0, 10,11,12,0});
  assert((decode(padded)->bgra == Bytes{15,16,17,255, 10,11,12,255}));
  std::cout << "clipboard_dib_test: ok\n";
}
