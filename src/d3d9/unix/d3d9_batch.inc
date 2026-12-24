/* SPDX-License-Identifier: GPL-3.0-or-later
 * Madeira Converter Exception, see LICENSE-MADEIRA.md.
 *
 * Included once, after the generated unix entry declarations. Only the
 * WoW64 init slot accepts these packets. Method dispatch still goes through
 * the ordinary unix entries, including their handle and array checks.
 */
#include <string.h>
#include "d3d9shim_batch.h"

static int d9b_constants(uint32_t *data, uint32_t first, uint32_t count,
                         uint32_t limit, uint32_t base, uint32_t vectors,
                         uint32_t *used)
{
    if (*data || !count || count > D9B_PER_SET || first >= limit ||
        count > limit - first || count > vectors - *used)
        return 0;
    /* The whole packet is inside the window. Only inline float values stay
     * in guest memory during this synchronous call. Never accept a pointer
     * from the record, even if it happens to be inside the window. */
    *data = base + *used * 4u * sizeof(float);
    *used += count;
    return 1;
}

static NTSTATUS d9b_dispatch(struct d9b_packet *p)
{
    const uint64_t device = p->device;
    const uint32_t count = p->count, vectors = p->vectors;
    const uint32_t base = (uint32_t)((uintptr_t)p->constants - ios_wow_base());
    struct d9b_record local[D9B_COMMANDS];
    uint32_t used = 0, draws = 0;

    if (!device || !count || count > D9B_COMMANDS || vectors > D9B_VECTORS)
        return STATUS_INVALID_PARAMETER;

    /* Validate every record before making the first call. A callback may
     * change the original packet, so never re-read its method, handles,
     * counts or array offsets while executing the validated sequence. */
    memcpy(local, p->commands, count * sizeof(*local));
    for (uint32_t i = 0; i < count; ++i) {
        struct d9b_record *r = &local[i];
        if (r->reserved)
            return STATUS_INVALID_PARAMETER;
        switch (r->op) {
#define D9B_CHECK(name) case D3D9OP_Device9Ex_##name: \
            if (r->args.name.self != device) return STATUS_INVALID_PARAMETER; \
            break;
            D9B_METHODS(D9B_CHECK)
#undef D9B_CHECK
        default:
            return STATUS_INVALID_PARAMETER;
        }
        if (r->op == D3D9OP_Device9Ex_DrawIndexedPrimitive) {
            const struct d3d9_Device9Ex_DrawIndexedPrimitive_params *d = &r->args.DrawIndexedPrimitive;
            if (++draws > D9B_DRAWS || d->primitive_type != D3DPT_TRIANGLELIST ||
                !d->vertex_count || !d->primitive_count)
                return STATUS_INVALID_PARAMETER;
        } else if (r->op == D3D9OP_Device9Ex_SetVertexShaderConstantF) {
            struct d3d9_Device9Ex_SetVertexShaderConstantF_params *s = &r->args.SetVertexShaderConstantF;
            if (!d9b_constants(&s->data, s->reg_idx, s->count, 256, base, vectors, &used))
                return STATUS_INVALID_PARAMETER;
        } else if (r->op == D3D9OP_Device9Ex_SetPixelShaderConstantF) {
            struct d3d9_Device9Ex_SetPixelShaderConstantF_params *s = &r->args.SetPixelShaderConstantF;
            if (!d9b_constants(&s->data, s->reg_idx, s->count, 224, base, vectors, &used))
                return STATUS_INVALID_PARAMETER;
        }
    }
    if (used != vectors)
        return STATUS_INVALID_PARAMETER;

    NTSTATUS status = STATUS_SUCCESS;
    uint32_t completed = 0, failed_op = 0;
    int32_t hr = 0;
    for (; completed < count; ++completed) {
        struct d9b_record *r = &local[completed];
        int32_t result;
        switch (r->op) {
#define D9B_CALL(name) case D3D9OP_Device9Ex_##name: \
            r->args.name.ret = E_FAIL; \
            status = _d3d9_Device9Ex_##name(&r->args.name); \
            result = r->args.name.ret; \
            break;
            D9B_METHODS(D9B_CALL)
#undef D9B_CALL
        default:
            return STATUS_INVALID_PARAMETER; /* excluded by the first pass */
        }
        if (status != STATUS_SUCCESS || result < 0) {
            failed_op = r->op;
            hr = result;
            break;
        }
    }
    p->completed = completed;
    p->failed_op = failed_op;
    p->hr = hr;
    p->seal = D9B_DONE;
    return status;
}

static NTSTATUS d9b_entry(void *arg)
{
    struct d3d9_init_params init;
    if (!D3D9_IN_WINDOW(arg, sizeof(init)))
        return STATUS_INVALID_PARAMETER;
    memcpy(&init, arg, sizeof(init));
    if (init.api_hash != D9B_PACKET) {
        int query = init.native_hash == D9B_QUERY &&
                    init.api_hash == D3D9SHIM_API_HASH &&
                    init.api_version == D3D9SHIM_API_VERSION &&
                    init.ptr_size == 4 && init.op_count == D3D9SHIM_OP_COUNT;
        NTSTATUS status = _d3d9_init(&init);
        if (query && status == STATUS_SUCCESS && init.status == D3D9SHIM_INIT_OK &&
            init.native_hash == D3D9SHIM_API_HASH)
            init.native_hash = D9B_ACK;
        memcpy(arg, &init, sizeof(init));
        return status;
    }

    /* Clear any previous completion before rejecting a truncated or
     * unaligned packet, provided the result fields themselves are in range. */
    if (!D3D9_IN_WINDOW(arg, offsetof(struct d9b_packet, commands)))
        return STATUS_INVALID_PARAMETER;
    memset((unsigned char *)arg + offsetof(struct d9b_packet, completed), 0,
           offsetof(struct d9b_packet, commands) - offsetof(struct d9b_packet, completed));
    if ((uintptr_t)arg % _Alignof(struct d9b_packet) ||
        !D3D9_IN_WINDOW(arg, sizeof(struct d9b_packet)))
        return STATUS_INVALID_PARAMETER;
    return d9b_dispatch(arg);
}
