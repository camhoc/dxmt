#pragma once
#include "dxso_decoder.hpp"
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace dxmt {

/* madeira [d3d9-varyings]: how a Direct3D 9 vertex shader hands its results to the pixel shader (shader model 3).
 * MADEIRA_D3D9_VARYINGS=0 turns it off: the shaders are then the same as before.
 *
 * Metal refuses a pipeline whose fragment function USES an input the vertex function does not produce (the draws are then
 * skipped). Direct3D 9 allows it. So: the vertex shader now hands over every semantic it declares, and a pixel shader input
 * that nothing produces reads zero. d3d9_shader.cpp puts the switch in the shader cache's key. */
inline bool
madeira_d3d9_varyings() {
  static const bool on = [] {
    const char *value = std::getenv("MADEIRA_D3D9_VARYINGS");
    return !(value && value[0] == '0' && !value[1]);
  }();
  return on;
}

/* madeira [psize-topology] (dxso_compile.cpp); d3d9_shader.cpp puts it in the shader cache's key too. */
inline bool
madeira_d3d9_psize_topology() {
  static const bool on = [] {
    const char *value = std::getenv("MADEIRA_D3D9_PSIZE_TOPOLOGY");
    return !(value && value[0] == '0' && !value[1]);
  }();
  return on;
}

/* The Metal name of a semantic, the same on both sides. Empty for the two that are built-in outputs, not varyings:
 * POSITION0 and PSIZE0. */
inline std::string
dxso_varying_name(DxsoUsage usage, uint32_t index) {
  const char *base = nullptr;
  switch (usage) {
  case DxsoUsage::Position:
    if (index == 0)
      return {};
    base = "POSITION";
    break;
  case DxsoUsage::PointSize:
    if (index == 0)
      return {};
    base = "PSIZE";
    break;
  case DxsoUsage::BlendWeight:
    base = "BLENDWEIGHT";
    break;
  case DxsoUsage::BlendIndices:
    base = "BLENDINDICES";
    break;
  case DxsoUsage::Normal:
    base = "NORMAL";
    break;
  case DxsoUsage::Texcoord:
    base = "TEXCOORD";
    break;
  case DxsoUsage::Tangent:
    base = "TANGENT";
    break;
  case DxsoUsage::Binormal:
    base = "BINORMAL";
    break;
  case DxsoUsage::TessFactor:
    base = "TESSFACTOR";
    break;
  case DxsoUsage::PositionT:
    base = "POSITIONT";
    break;
  case DxsoUsage::Color:
    base = "COLOR";
    break;
  case DxsoUsage::Fog:
    base = "FOG";
    break;
  case DxsoUsage::Depth:
    base = "DEPTH";
    break;
  case DxsoUsage::Sample:
    base = "SAMPLE";
    break;
  }
  return base ? std::string(base) + std::to_string(index) : std::string{};
}

/* Bit i: the i-th declaration of a shader model 3 pixel shader names a semantic that the vertex stage does not produce.
 * vs is null for the generated fixed-function vertex shader; position_transformed is its XYZRHW form, which hands six
 * more semantics through (ffp_compile.cpp). 0 for older pixel shaders: every vertex shader makes all they can read. */
inline uint32_t
dxso_missing_ps_inputs(const DxsoShaderMetadata &ps, const DxsoShaderMetadata *vs, bool position_transformed) {
  if (ps.major < 3 || !madeira_d3d9_varyings())
    return 0;
  uint32_t missing = 0;
  for (size_t i = 0; i < ps.dcls.size() && i < 32; ++i) {
    const auto &in = ps.dcls[i];
    if (in.bound_to.type != DxsoRegisterType::Input)
      continue;
    const DxsoUsage usage = in.dcl.usage;
    const uint32_t index = in.dcl.usage_index;
    if (dxso_varying_name(usage, index).empty())
      continue;
    // Every vertex function has these, written or not.
    if ((usage == DxsoUsage::Color && index < 2) || (usage == DxsoUsage::Texcoord && index < 8) ||
        (usage == DxsoUsage::Fog && index == 0))
      continue;
    bool made = false;
    if (vs) {
      if (vs->major >= 3)
        for (const auto &out : vs->dcls)
          if (out.bound_to.type == DxsoRegisterType::Output && out.bound_to.num < 16 && out.dcl.usage == usage &&
              out.dcl.usage_index == index)
            made = true;
    } else if (position_transformed && index == 0) {
      made = usage == DxsoUsage::BlendWeight || usage == DxsoUsage::BlendIndices || usage == DxsoUsage::Normal ||
             usage == DxsoUsage::Tangent || usage == DxsoUsage::Binormal || usage == DxsoUsage::Depth;
    }
    if (!made)
      missing |= 1u << i;
  }
  return missing;
}

} // namespace dxmt
