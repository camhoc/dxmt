#pragma once
#include <cstdlib>

namespace dxmt {

/* madeira [shader-fixes]: repairs in the Direct3D 10/11 shader translator that change the shaders it makes.
 * MADEIRA_DXMT_SHADER_FIXES=0 turns them off. dxmt_shader_cache.cpp (Direct3D 11) and madeira_ir_unix.mm (Direct3D 12 with DXBC
 * shaders) keep the two kinds of shader apart. Each place that asks says what it repairs. */
inline bool
madeira_shader_fixes() {
  static const bool on = [] {
    const char *value = std::getenv("MADEIRA_DXMT_SHADER_FIXES");
    return !(value && value[0] == '0' && !value[1]);
  }();
  return on;
}

} // namespace dxmt
