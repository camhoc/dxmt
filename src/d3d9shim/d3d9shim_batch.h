/* SPDX-License-Identifier: GPL-3.0-or-later
 * NFS World experiment. Madeira Converter Exception, see LICENSE-MADEIRA.md.
 * Only the WoW64 table gains the extension. The ordinary init request
 * carries a capability probe in the otherwise output-only native_hash.
 * Old receivers overwrite the probe with the API hash, leaving batching off.
 */
#ifndef MADEIRA_D3D9SHIM_BATCH_H
#define MADEIRA_D3D9SHIM_BATCH_H

#include "d3d9shim_ops.h"

#define D9B_QUERY  0x4e46535142415401ull
#define D9B_ACK    0x4e46534142415401ull
#define D9B_PACKET 0x4e46535042415401ull
#define D9B_DONE   0x4e465301u
#define D9B_COMMANDS 128u
#define D9B_DRAWS 8u
#define D9B_VECTORS 640u
#define D9B_PER_SET 32u

/* A closed set. Only the two constant setters have pointer fields.
 * Their data fields are zero on the wire. Vectors follow in command
 * order. No guest address or lifetime is borrowed from the application. */
#define D9B_METHODS(X) \
    X(SetRenderState) X(SetSamplerState) X(SetTextureStageState) \
    X(SetTexture) X(SetVertexDeclaration) X(SetIndices) X(SetStreamSource) \
    X(SetVertexShader) X(SetPixelShader) \
    X(SetVertexShaderConstantF) X(SetPixelShaderConstantF) \
    X(DrawIndexedPrimitive)

struct d9b_record {
    uint32_t op, reserved;
    union {
#define D9B_ARG(name) struct d3d9_Device9Ex_##name##_params name;
        D9B_METHODS(D9B_ARG)
#undef D9B_ARG
    } args;
};

struct d9b_packet {
    uint64_t magic, device;
    uint32_t count, vectors;
    uint32_t completed, failed_op;
    int32_t hr;
    uint32_t seal;
    struct d9b_record commands[D9B_COMMANDS];
    float constants[D9B_VECTORS][4];
};

_Static_assert(sizeof(struct d9b_record) == 48, "d3d9 batch record");
_Static_assert(offsetof(struct d9b_packet, commands) == 40, "d3d9 batch header");
_Static_assert(sizeof(struct d9b_packet) == 16424, "d3d9 batch wire size");

#endif
