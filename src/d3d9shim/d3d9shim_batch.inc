/* SPDX-License-Identifier: GPL-3.0-or-later
 * Madeira Converter Exception, see LICENSE-MADEIRA.md.
 * Included by d3d9shim_main.c. Keep phase 1's generated shadow updates.
 * Each non-queued unix call is an ordering barrier, including final Release.
 */
#include "d3d9shim_batch.h"

enum { D9B_STREAM = 1, D9B_INDEX = 2, D9B_DECL = 4,
       D9B_BOUND = D9B_STREAM | D9B_INDEX | D9B_DECL };

static struct {
    struct d9b_packet packet;
    struct d3d9shim_device *device;
    CRITICAL_SECTION lock;
    DWORD owner;
    unsigned int draws, mapped, recording, busy, stopped, known;
    unsigned int frames, candidates, sent, batches, calls;
} d9b;
static int d9b_ready, d9b_profile;

/* The explicit control run needs the same device lifetime as the batch run.
 * With no variable set, even nfsw.exe stays on the stock path. */
int d3d9shim_nfsw_profile(void) { return d9b_profile; }

/* Madeira port (credit: ssbert8, https://github.com/ssbert8/Madeira commit 41f72cbd, GPL-3.0-or-later):
 * env MADEIRA_NFSW_BATCH = 1 batches, = c is the synchronous control run (the original's 0),
 * = 0 or unset is the stock path (rule-18 off line). */
static int d9b_requested(uint32_t ptr_size)
{
    WCHAR path[MAX_PATH];
    char flag[2];
    DWORD n;
    if (D3D9SHIM_PHASE != 1 || ptr_size != 4 ||
        GetEnvironmentVariableA("MADEIRA_NFSW_BATCH", flag, sizeof(flag)) != 1 ||
        (flag[0] != 'c' && flag[0] != '1'))
        return 0;
    n = GetModuleFileNameW(NULL, path, MAX_PATH);
    if (n < 8 || n >= MAX_PATH || (n > 8 && path[n-9] != '\\' && path[n-9] != '/'))
        return 0;
    if (_wcsicmp(path + n - 8, L"nfsw.exe")) return 0;
    d9b_profile = 1;
    if (flag[0] == 'c') d9b_trace("[nfsw-batch] control=1 enabled=0");
    return flag[0] == '1';
}

static void d9b_enable(void)
{
    InitializeCriticalSection(&d9b.lock);
    d9b.packet.magic = D9B_PACKET;
    d9b_ready = 1;
    d9b_trace("[nfsw-batch] negotiated=1");
}

/* One delivery attempt, even on arena exhaustion. A prefix of the packet
 * may have completed. An earlier command may already have returned D3D_OK. */
static int d9b_send(void)
{
    struct d9b_packet *p = &d9b.packet;
    LONG rc;
    char msg[196];

    if (!p->count) return 1;
    p->seal = p->completed = p->failed_op = 0;
    p->hr = 0;
    d9b.busy = 1;
    rc = __wine_unix_call_dispatcher(__wine_unixlib_handle, D3D9OP_init, p);
    d9b.busy = 0;
    if (rc || p->seal != D9B_DONE || p->hr < 0 || p->failed_op || p->completed != p->count) {
        d9b.stopped = 1;
        snprintf(msg, sizeof(msg), "[nfsw-batch] disabled op=%u completed=%u/%u hr=%08x status=%08x",
                 p->failed_op, p->completed, p->count, (unsigned)p->hr, (unsigned)rc);
        d9b_trace(msg);
    } else {
        d9b.calls++;
        d9b.batches += d9b.draws != 0;
        d9b.sent += d9b.draws;
    }
    p->count = p->vectors = d9b.draws = 0;
    return !d9b.stopped;
}

void d3d9shim_batch_device(struct d3d9shim_device *dev)
{
    if (!d9b_ready) return;
    EnterCriticalSection(&d9b.lock);
    if (d9b.device || !dev || !dev->hdr.native || dev->multithreaded || dev->can_software_vp ||
        !dev->can_hardware_vp || dev->vs_const_f_count != 256) {
        if (!d9b.busy) d9b_send();
        d9b.stopped = 1;
        d9b_trace("[nfsw-batch] disabled on unsupported or additional device");
    } else if (!d9b.stopped) {
        d9b.device = dev;
        d9b.packet.device = dev->hdr.native;
        d9b.owner = GetCurrentThreadId();
        d9b_trace("[nfsw-batch] enabled=1 limit=8");
    }
    LeaveCriticalSection(&d9b.lock);
}

static int d9b_draw_ok(const struct d3d9_Device9Ex_DrawIndexedPrimitive_params *p)
{
    struct d3d9shim_device *dev = d9b.device;
    struct d3d9shim_object *v = dev->stream_buffers[0], *i = dev->index_buffer;
    const struct d3d9shim_impl *vb, *ib;
    unsigned int j, width, stride = dev->stream_strides[0];
    int64_t first = (int32_t)p->base_vertex_idx + (int64_t)p->min_vertex_idx;

    d9b.candidates++;
    if (p->primitive_type != D3DPT_TRIANGLELIST || !p->vertex_count || !p->primitive_count ||
        d9b.known != D9B_BOUND || !v || !i || !v->native || !i->native ||
        !dev->vertex_declaration || !dev->vertex_declaration->native ||
        dev->vertex_declaration->kind != D3D9SHIM_KIND_VERTEXDECL ||
        !stride || stride > 256 || first < 0 ||
        v->kind != D3D9SHIM_KIND_VERTEXBUFFER || i->kind != D3D9SHIM_KIND_INDEXBUFFER)
        return 0;
    for (j = 1; j < D3D9_MAX_VERTEX_STREAMS; j++)
        if (dev->stream_buffers[j]) return 0;
    vb = D3D9SHIM_IMPL(v);
    ib = D3D9SHIM_IMPL(i);
    width = ib->batch_index_format == D3DFMT_INDEX16 ? 2 :
            ib->batch_index_format == D3DFMT_INDEX32 ? 4 : 0;
    /* World also streams transient geometry through a 768 KiB buffer.
     * Leave that path synchronous, as well as unknown buffer sizes. */
    return width && vb->batch_bytes != 768u * 1024u &&
           dev->stream_offsets[0] + ((uint64_t)first + p->vertex_count) * stride <= vb->batch_bytes &&
           ((uint64_t)p->start_idx + 3ull * p->primitive_count) * width <= ib->batch_bytes;
}

/* The normal phase-1 shadow can still refer to the bindings from before a
 * UP draw, or to a recorded state block. Wait for explicit rebinds. */
static void d9b_bound(unsigned int op, const void *block)
{
    if (d9b.recording) return;
    if (op == D3D9OP_Device9Ex_SetStreamSource) {
        const struct d3d9_Device9Ex_SetStreamSource_params *p = block;
        if (!p->stream_idx && SUCCEEDED(p->ret)) d9b.known |= D9B_STREAM;
    } else if (op == D3D9OP_Device9Ex_SetIndices) {
        if (SUCCEEDED(((const struct d3d9_Device9Ex_SetIndices_params *)block)->ret))
            d9b.known |= D9B_INDEX;
    } else if (op == D3D9OP_Device9Ex_SetVertexDeclaration) {
        if (SUCCEEDED(((const struct d3d9_Device9Ex_SetVertexDeclaration_params *)block)->ret))
            d9b.known |= D9B_DECL;
    }
}

/* Return 1 when queued, 0 to use the original path, -1 if this packet failed.
 * Only generated calls with an HRESULT and a fixed argument layout qualify. */
static int d9b_append(unsigned int op, void *block, unsigned int size)
{
    struct d9b_packet *p = &d9b.packet;
    struct d9b_record *r;
    uint64_t self;
    uint32_t first = 0, count = 0, source = 0, limit = 0;
    int32_t *result;

    switch (op) {
#define D9B_CASE(name) case D3D9OP_Device9Ex_##name: \
        if (size != sizeof(struct d3d9_Device9Ex_##name##_params)) return 0; \
        result = &((struct d3d9_Device9Ex_##name##_params *)block)->ret; break;
        D9B_METHODS(D9B_CASE)
#undef D9B_CASE
    default: return 0;
    }
    memcpy(&self, block, sizeof(self));
    if (self != p->device) return 0;
    if (op == D3D9OP_Device9Ex_SetSamplerState &&
        ((const struct d3d9_Device9Ex_SetSamplerState_params *)block)->state > D3DSAMP_DMAPOFFSET)
        return 0;
    if (op == D3D9OP_Device9Ex_SetStreamSource &&
        ((const struct d3d9_Device9Ex_SetStreamSource_params *)block)->stream_idx >= D3D9_MAX_VERTEX_STREAMS)
        return 0;
    if (op == D3D9OP_Device9Ex_DrawIndexedPrimitive && !d9b_draw_ok(block))
        return 0;
    if (op == D3D9OP_Device9Ex_SetVertexShaderConstantF) {
        const struct d3d9_Device9Ex_SetVertexShaderConstantF_params *c = block;
        first = c->reg_idx; count = c->count; source = c->data; limit = 256;
    } else if (op == D3D9OP_Device9Ex_SetPixelShaderConstantF) {
        const struct d3d9_Device9Ex_SetPixelShaderConstantF_params *c = block;
        first = c->reg_idx; count = c->count; source = c->data; limit = 224;
    }
    if (limit && (!source || !count || count > D9B_PER_SET || first > limit - count ||
                  source > UINT32_MAX - count * 16u))
        return 0;
    if (p->count == D9B_COMMANDS || count > D9B_VECTORS - p->vectors)
        if (!d9b_send()) return 0;
    r = &p->commands[p->count++];
    r->op = op;
    r->reserved = 0;
    memcpy(&r->args, block, size);
    if (count) {
        memcpy(&p->constants[p->vectors], (const void *)(uintptr_t)source, count * 16u);
        p->vectors += count;
        if (op == D3D9OP_Device9Ex_SetVertexShaderConstantF)
            r->args.SetVertexShaderConstantF.data = 0;
        else
            r->args.SetPixelShaderConstantF.data = 0;
    }
    if (op == D3D9OP_Device9Ex_DrawIndexedPrimitive && ++d9b.draws == D9B_DRAWS) {
        if (!d9b_send()) return -1;
    }
    *result = D3D_OK;
    d9b_bound(op, block);
    return 1;
}

static void d9b_report(void)
{
    char msg[196];
    if (++d9b.frames != 120) return;
    snprintf(msg, sizeof(msg),
             "[nfsw-batch] presents=120 candidates=%u grouped=%u drawPackets=%u packets=%u",
             d9b.candidates, d9b.sent, d9b.batches, d9b.calls);
    d9b_trace(msg);
    d9b.frames = d9b.candidates = d9b.sent = d9b.batches = d9b.calls = 0;
}

/* The device is single-threaded, but a second thread can still show up.
 * Drain once, then leave all subsequent calls on the original path. */
static int d9b_route(unsigned int op, void *block, unsigned int size)
{
    int queued = 0;
    EnterCriticalSection(&d9b.lock);
    if (d9b.stopped || !d9b.device) goto out;
    if (d9b.busy) {
        d9b.stopped = 1;
        goto out;
    }
    if (GetCurrentThreadId() != d9b.owner) {
        d9b_send();
        d9b.stopped = 1;
        d9b_trace("[nfsw-batch] disabled on thread change");
        goto out;
    }
    if (!d9b.mapped && !d9b.recording && d9b.device->in_scene)
        queued = d9b_append(op, block, size);
    if (!queued) {
        /* Even a late error must not swallow a Release, Unlock or Reset. */
        d9b_send();
        switch (op) {
        case D3D9OP_Device9Ex_Present:
        case D3D9OP_Device9Ex_PresentEx:
        case D3D9OP_SwapChain9Ex_Present:
            d9b_report();
            break;
        case D3D9OP_Device9Ex_BeginStateBlock:
            d9b.recording = 1;
            d9b.known = 0;
            break;
        case D3D9OP_StateBlock9_Apply:
            d9b.known = 0;
            break;
        case D3D9OP_Device9Ex_DrawPrimitiveUP:
            d9b.known &= ~D9B_STREAM;
            break;
        case D3D9OP_Device9Ex_DrawIndexedPrimitiveUP:
            d9b.known &= ~(D9B_STREAM | D9B_INDEX);
            break;
        case D3D9OP_Device9Ex_SetFVF:
            d9b.known &= ~D9B_DECL;
            break;
        case D3D9OP_Device9Ex_SetStreamSourceFreq:
            if (size == sizeof(struct d3d9_Device9Ex_SetStreamSourceFreq_params) &&
                ((const struct d3d9_Device9Ex_SetStreamSourceFreq_params *)block)->frequency == 1)
                break;
            /* fall through */
        case D3D9OP_Device9Ex_Release:
        case D3D9OP_Device9Ex_Reset:
        case D3D9OP_Device9Ex_ResetEx:
            /* The shim cannot reconstruct all bindings after these calls. */
            d9b.stopped = 1;
            d9b.device = NULL;
            d9b_trace("[nfsw-batch] disabled on device or stream state change");
            break;
        }
    }
out:
    LeaveCriticalSection(&d9b.lock);
    return queued;
}

static void d9b_result(unsigned int op, const void *block)
{
    int change;
    switch (op) {
    case D3D9OP_Device9Ex_SetStreamSource:
    case D3D9OP_Device9Ex_SetIndices:
    case D3D9OP_Device9Ex_SetVertexDeclaration:
        EnterCriticalSection(&d9b.lock);
        d9b_bound(op, block);
        LeaveCriticalSection(&d9b.lock);
        return;
    case D3D9OP_Device9Ex_EndStateBlock:
        if (FAILED(((const struct d3d9_Device9Ex_EndStateBlock_params *)block)->ret)) return;
        change = 0;
        break;
#define D9B_MAP(name, dir) case D3D9OP_##name: \
        if (FAILED(((const struct d3d9_##name##_params *)block)->ret)) return; \
        change = dir; break;
    D9B_MAP(VertexBuffer9_Lock, 1)
    D9B_MAP(VertexBuffer9_Unlock, -1)
    D9B_MAP(IndexBuffer9_Lock, 1)
    D9B_MAP(IndexBuffer9_Unlock, -1)
#undef D9B_MAP
    default: return;
    }
    EnterCriticalSection(&d9b.lock);
    if (!change) d9b.recording = 0;
    else if (change > 0) d9b.mapped++;
    else if (d9b.mapped) d9b.mapped--;
    else d9b.stopped = 1;
    LeaveCriticalSection(&d9b.lock);
}
