import 'package:flutter/gestures.dart';

/// Flutter mask and MouseFlag down value. Each up immediately follows its down.
/// Wire values 7, 8 and 9 are reserved for scrolling and relative motion.
const remoteMouseButtons = [
  (kPrimaryButton, 1),
  (kSecondaryButton, 3),
  (kTertiaryButton, 5),
  (kBackMouseButton, 10),
  (kForwardMouseButton, 12),
];

bool isRemoteButtonDown(int flag) => switch (flag) {
  1 || 3 || 5 || 10 || 12 => true,
  _ => false,
};
