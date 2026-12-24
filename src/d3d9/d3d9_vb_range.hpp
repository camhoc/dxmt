// SPDX-License-Identifier: Zlib
// Vertex-buffer range refresh (DXMT_D9_VB_RANGE), the vertex counterpart of
// MTLD3D9IndexBuffer::refreshRange. From BCD (https://github.com/thebcd69/bcd-games,
// tools/patch-dxmt-d9-vb-range.py, Resident Evil 4 at 4 FPS); written again for
// Madeira's index-range design by MrBouza with Claude, 2026-12-22.
//
// Which bytes of each bound vertex buffer a non-indexed draw reads. Pure (no
// Metal, no COM, no Direct3D headers), so tests/host/check-dxmt-d9-vb-range.py
// compiles and runs it on the host. MTLD3D9Device::BuildDrawCapture feeds it the
// bound streams and declaration and calls MTLD3D9VertexBuffer::refreshRange for a
// stream it ranges, refreshWholeMirror for every other.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace dxmt {
namespace d9vb {

// D3D9_MAX_VERTEX_STREAMS, D3DDECL_END's stream, D3DDECLTYPE_UNUSED and
// D3DDECLMETHOD_DEFAULT, repeated so that this header needs no Direct3D include;
// d3d9_device.cpp static_asserts them.
constexpr uint32_t kMaxStreams = 16;
constexpr uint8_t kEndStream = 0xff;
constexpr uint8_t kTypeUnused = 17;
constexpr uint8_t kMethodDefault = 0;

// The switch, read once (d3d9_buffer.cpp): off unless DXMT_D9_VB_RANGE=1.
bool rangeRefreshEnabled();
// d9-indexed-vertex-range, read once: off unless DXMT_D9_VB_RANGE_INDEXED=1 (and DXMT_D9_VB_RANGE=1).
bool indexedRangeEnabled();

// The most index bytes an indexed draw may have to be scanned, and the smallest changed vertex buffer worth it.
constexpr uint32_t kMaxIndexBytes = 16384;
constexpr uint32_t kMinIndexedBuffer = 256 * 1024;

// Which vertices an indexed draw reads: [first, first + count), from its own indices. Never from
// MinVertexIndex/NumVertices, which games fill in wrongly. False (the whole mirrors, as before) for
// an empty or partial range, a strip restart value, or a vertex before 0.
// From BCD (https://github.com/thebcd69/bcd-games, tools/patch-dxmt-d9-indexed-vb.py), copyright 2026
// thebcd69 (BCD), GPL-3.0-only, additional terms in LICENSE-BCD.md; modified for Madeira 2026-12-24.
inline bool
indexedVertices(const void *indices, uint64_t bytes, uint32_t width, int32_t base, uint32_t &first, uint32_t &count) {
  if (!indices || !bytes || bytes > kMaxIndexBytes || (width != 2 && width != 4) || bytes % width)
    return false;
  uint32_t low = UINT32_MAX, high = 0;
  for (uint32_t i = 0; i < bytes; i += width) {
    uint32_t v = 0;
    if (width == 2) {
      uint16_t v16;
      std::memcpy(&v16, static_cast<const char *>(indices) + i, 2);
      v = v16;
    } else {
      std::memcpy(&v, static_cast<const char *>(indices) + i, 4);
    }
    if (v == (width == 2 ? 0xffffu : 0xffffffffu))
      return false;
    if (v < low) low = v;
    if (v > high) high = v;
  }
  const int64_t begin = int64_t(base) + low, last = int64_t(base) + high;
  if (begin < 0 || last >= INT32_MAX)
    return false;
  first = uint32_t(begin);
  count = uint32_t(last - begin + 1);
  return true;
}

// Bytes of one element of each D3DDECLTYPE (FLOAT1 .. FLOAT16_4); 0 for any other value.
inline uint32_t
declTypeSize(uint8_t type) {
  static const uint8_t sizes[17] = {4, 8, 12, 16, 4, 4, 4, 8, 4, 4, 8, 4, 8, 4, 4, 4, 8};
  return type < 17 ? sizes[type] : 0;
}

// One bound stream: `id` names the vertex buffer (0: none bound), the rest is SetStreamSource /
// SetStreamSourceFreq state and the buffer's size.
struct Stream {
  uintptr_t id = 0;
  uint32_t size = 0, offset = 0, stride = 0, freq = 1;
};

// One D3DVERTEXELEMENT9, the fields this needs.
struct Element {
  uint8_t stream = 0, type = 0, method = 0;
  uint16_t offset = 0;
};

// What a stream's buffer stores before the draw: `ranged` the bytes [begin, end), else the whole mirror.
struct Plan {
  bool ranged = false;
  uint32_t begin = 0, end = 0;
};

// The vertices [start, start + count) of every bound stream are what a non-indexed draw reads. A stream gets a range only when
// that can be trusted; otherwise it keeps the whole-mirror refresh it always had:
//   - stepped with a frequency other than 1 (instancing), a stride of 0, or bound to the same buffer as another stream (two
//     ranges of one buffer would each rename it: the first store would be lost);
//   - read by no element, or by an element that is not D3DDECLMETHOD_DEFAULT, of an unknown type, or reaching past the stride;
//   - nothing of the range inside the buffer.
// Returns how many streams were ranged.
inline uint32_t
planDraw(const Stream (&streams)[kMaxStreams], const Element *elements, size_t elementCount, uint32_t start, uint32_t count,
         Plan (&out)[kMaxStreams]) {
  for (uint32_t s = 0; s < kMaxStreams; ++s)
    out[s] = Plan{};
  bool read[kMaxStreams] = {}, doubtful[kMaxStreams] = {};
  for (size_t i = 0; i < elementCount; ++i) {
    const Element &e = elements[i];
    if (e.stream == kEndStream || e.type == kTypeUnused)
      continue;
    if (e.stream >= kMaxStreams)
      return 0;   // not a valid declaration: every stream whole
    read[e.stream] = true;
    const uint32_t size = declTypeSize(e.type);
    if (e.method != kMethodDefault || size == 0 || uint32_t(e.offset) + size > streams[e.stream].stride)
      doubtful[e.stream] = true;
  }
  uint32_t ranged = 0;
  for (uint32_t s = 0; s < kMaxStreams; ++s) {
    const Stream &st = streams[s];
    if (!st.id || count == 0 || !read[s] || doubtful[s] || st.stride == 0 || st.freq != 1)
      continue;
    bool shared = false;
    for (uint32_t t = 0; t < kMaxStreams; ++t)
      shared |= t != s && streams[t].id == st.id;
    if (shared)
      continue;
    const uint64_t begin = uint64_t(st.offset) + uint64_t(start) * st.stride;
    const uint64_t end = begin + uint64_t(count) * st.stride;
    if (begin >= st.size)
      continue;
    out[s].ranged = true;
    out[s].begin = uint32_t(begin);
    out[s].end = uint32_t(end < st.size ? end : st.size);
    ++ranged;
  }
  return ranged;
}

} // namespace d9vb
} // namespace dxmt
