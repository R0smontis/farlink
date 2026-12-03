/*
 * @Author: Farlink contributors
 * @Date: 2026-12-02
 * Copyright (c) 2026 by Farlink contributors.
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include <iostream>

#include "network/lan/lan_media_plan.h"

namespace {

int failures = 0;

void Expect(const char* name, std::size_t actual, std::size_t expected) {
  if (actual == expected) return;
  std::cerr << name << ": expected " << expected << ", got " << actual
            << '\n';
  ++failures;
}

}  // namespace

int main() {
  using crossdesk::lan::VideoStreamCountForSession;

  // Hosts must keep capturing and advertising every local display.
  Expect("host-one-display", VideoStreamCountForSession(true, 1), 1);
  Expect("host-two-displays", VideoStreamCountForSession(true, 2), 2);

  // Local capture permissions and connected displays cannot turn a viewer
  // into a sender or require it to provide an encoder.
  Expect("captureless-controller", VideoStreamCountForSession(false, 0), 0);
  Expect("controller-two-displays", VideoStreamCountForSession(false, 2), 0);

  if (failures != 0) {
    std::cerr << failures << " expectation(s) failed\n";
    return 1;
  }
  std::cout << "lan media plan: ok\n";
  return 0;
}
