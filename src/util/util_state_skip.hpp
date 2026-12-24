/*
 * util_state_skip.hpp -- madeira [state-skip], env MADEIRA_DXMT_STATE_SKIP = 1.
 *
 * Direct3D 11 state that a game sets again without changing it is not encoded
 * again: blend factor, depth-stencil state, empty shader stages, input layout,
 * index and vertex buffers, the default rasterizer state. The initial data of a
 * depth-stencil texture is split and written at once.
 *
 * Ported from Mullion by BOR1NG (Avery Felts, https://github.com/aaf2tbz),
 * https://github.com/aaf2tbz/mullion commits 145cb76e, 79f6b6e1, cb7ecf22,
 * 952ac851, 0b7b613f and 75d828aa. The off switch is Madeira's.
 *
 * Off by default (unset or anything but 1): as before. Read once per process.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#pragma once

#include "log/log.hpp"
#include "util_env.hpp"

namespace dxmt {

inline bool
MadeiraStateSkip() {
  static const bool on = [] {
    const bool v = env::getEnvVar("MADEIRA_DXMT_STATE_SKIP") == "1";
    if (v)
      Logger::info("[state-skip] on (MADEIRA_DXMT_STATE_SKIP=1)");
    return v;
  }();
  return on;
}

} // namespace dxmt
