#pragma once
// Shared by the UMDF driver and the user-mode service. All wire fields are
// bytes. Touch locations are little-endian hundredths of a millimetre.
#define PAD_INPUT 1
#define PAD_CAPS 2
#define PAD_CERT 3
#define PAD_MODE 4
#define PAD_SWITCH 5
#define PAD_MOUSE 6
#define PAD_CONTROL 7
#define PAD_STATUS 8
#define PAD_FINGERS 5
#define PAD_WIDTH 13000
#define PAD_HEIGHT 8000
#define PAD_SCAN (1 + 5 * PAD_FINGERS)
#define PAD_COUNT (PAD_SCAN + 2)
#define PAD_BYTES (PAD_COUNT + 2)
#define PAD_VENDOR 0x4641
#define PAD_PRODUCT 0x4c50

static inline int ValidPadReport(const unsigned char* bytes) {
  unsigned mask = 0, i;
  if (bytes[0] != PAD_CONTROL || !bytes[PAD_COUNT] ||
      bytes[PAD_COUNT] > PAD_FINGERS || bytes[PAD_COUNT + 1])
    return 0;
  for (i = 0; i < bytes[PAD_COUNT]; ++i) {
    const unsigned char* finger = bytes + 1 + i * 5;
    unsigned id = finger[0] >> 2;
    if (!(finger[0] & 1) || id >= PAD_FINGERS || (mask & (1u << id)) ||
        (finger[1] | (finger[2] << 8)) >= PAD_WIDTH ||
        (finger[3] | (finger[4] << 8)) >= PAD_HEIGHT)
      return 0;
    mask |= 1u << id;
  }
  for (i = 1 + 5 * bytes[PAD_COUNT]; i < PAD_SCAN; ++i)
    if (bytes[i]) return 0;
  return 1;
}
