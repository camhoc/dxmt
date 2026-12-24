/* dxmt-nv12 (Madeira fix, Dec 21 2026).
 * NV12 video textures for Direct3D 11 (Media Foundation H.264 decode output),
 * plus an in-process keyed mutex for the shared video textures.
 * Ported from VertXcorporation's "Meowmeow" release (MadeiraFIXofDrunkenGoddessREFLUX,
 * 0024-nv12-mods.patch in Madeira_221_mods_project_files.zip). Credit: VertXcorporation.
 * Changed for Madeira: the RG32 Apple9 rule is NOT turned on by default here.
 * DXMT is zlib-licensed; this change is offered under the same terms. */
#pragma once
#include "util_env.hpp"

namespace dxmt {

/* NV12 video textures and the in-process keyed mutex that goes with them.
 * Off unless the game's settings say "env.MADEIRA_NV12 = 1": by default the
 * library behaves as it did before NV12 support was added. */
inline bool
Nv12Enabled() {
  static const bool enabled = env::getEnvVar("MADEIRA_NV12") == "1";
  return enabled;
}

} // namespace dxmt
