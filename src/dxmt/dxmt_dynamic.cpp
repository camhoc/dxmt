#include "dxmt_dynamic.hpp"
#include "dxmt_texture.hpp"
#include "dxmt_mem_census.hpp"
#include "util_env.hpp"
#include "log/log.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <string>

namespace dxmt {

/* DXMT_DYN_KEEP = <entries>, default unset/0 = off.
 *
 * Off, a DynamicBuffer keeps at most DYN_KEEP_ELIGIBLE (64) retired names. A constant
 * buffer that the game renames once per draw (Dark Souls III: ~600 draws a frame)
 * retires ~600 names a frame; as soon as the GPU catches up, the trim below frees all
 * but 64, and the next frame mints ~540 brand-new Metal buffers for it again: 15-30k
 * fresh MTLBuffers a second (~1000 a frame, avg 438 bytes), each a newBuffer plus a
 * release on the game's own render threads.
 *
 * On, an instance keeps up to max(64, min(DXMT_DYN_KEEP, DXMT_DYN_KEEP_KB*1024/length))
 * retired names (DXMT_DYN_KEEP_KB default 4096): a 256-byte constant buffer keeps up to
 * DXMT_DYN_KEEP, a 64 KB buffer still 64. The O(depth) census walk (ml681 per-instance
 * statistics) is skipped in this mode -- with ~1000 retained names it would cost more
 * than it measures; [dyn-census] then shows stale per-instance rows, [trim] and
 * "dynamic recycle" totals stay exact. */
static uint32_t
dynKeepFor(uint64_t length) {
  static const uint32_t keep_n = [] {
    const std::string v = env::getEnvVar("DXMT_DYN_KEEP");
    long n = v.empty() ? 0 : std::strtol(v.c_str(), nullptr, 0);
    if (n < 0) n = 0;
    if (n > 65536) n = 65536;
    if (n)
      ERR("[dyn-keep] DXMT_DYN_KEEP=", n, " (retired names kept per dynamic buffer)");
    return (uint32_t)n;
  }();
  static const uint64_t budget = [] {
    const std::string v = env::getEnvVar("DXMT_DYN_KEEP_KB");
    long kb = v.empty() ? 4096 : std::strtol(v.c_str(), nullptr, 0);
    if (kb < 0) kb = 0;
    return (uint64_t)kb * 1024;
  }();
  if (!keep_n)
    return 0;
  uint64_t by_bytes = length ? budget / length : keep_n;
  uint64_t k = std::min<uint64_t>(keep_n, by_bytes);
  return (uint32_t)std::max<uint64_t>(k, 64);
}

/* MADEIRA (dyn-keep-mb): env.MADEIRA_DXMT_DYN_KEEP_MB = <MiB>, default unset/0 = off.
 *
 * Both modes above keep at least 64 retired names per dynamic buffer, whatever its
 * size. For a big dynamic vertex buffer that is a lot of memory: FIFA 12 (32-bit,
 * D3D9, 0.2.181 player log) renames a ~24 MB buffer, and the census just before the
 * 32-bit window ran out read "buffers by size: ... >16M 1792MB/1510" with
 * "buffer live 1808MB", then "[va-scan] FAILED window 0x7900110000..0x7a00000000
 * size 0x17f0000 ... gaps-exhausted" and the newBuffer refusal. On a 32-bit guest
 * every CpuPlaced name lives inside the 4 GB guest window.
 *
 * On, a buffer keeps at most max(2, <MiB>*1MiB / length) GPU-complete retired names
 * when that is fewer than the mode above would keep. Only entries the GPU has
 * finished with are ever released (same rule as the trims above), so this can only
 * cost reuse hits (more fresh allocations), never correctness. Small buffers are
 * untouched: a 64 KB buffer under a 256 MiB cap still keeps its 64. */
static uint32_t
dynKeepCapFor(uint64_t length) {
  static const uint64_t cap_bytes = [] {
    const std::string v = env::getEnvVar("MADEIRA_DXMT_DYN_KEEP_MB");
    long mb = v.empty() ? 0 : std::strtol(v.c_str(), nullptr, 0);
    if (mb < 0) mb = 0;
    if (mb)
      ERR("[dyn-keep-mb] MADEIRA_DXMT_DYN_KEEP_MB=", mb,
          " (retired names of a big dynamic buffer capped by bytes; off: env.MADEIRA_DXMT_DYN_KEEP_MB = 0)");
    return (uint64_t)mb << 20;
  }();
  if (!cap_bytes || !length)
    return 0;
  uint64_t k = cap_bytes / length;
  return (uint32_t)std::max<uint64_t>(std::min<uint64_t>(k, 65536), 2);
}

DynamicBuffer::DynamicBuffer(Buffer *buffer, Flags<BufferAllocationFlag> flags) :
    buffer(buffer),
    flags_(flags),
    name_(buffer->current()) {
  /* ml681 */
  g_live_dynbuf.created.fetch_add(1, std::memory_order_relaxed);   /* ml684 */
  census_id_ = g_dyn_next_id.fetch_add(1, std::memory_order_relaxed);
  if (census_id_ < DYN_CENSUS_SLOTS)
    g_dyn_stats[census_id_].length.store(buffer ? buffer->length() : 0, std::memory_order_relaxed);
}

void
DynamicBuffer::incRef() {
  refcount_.fetch_add(1u, std::memory_order_acquire);
};

void
DynamicBuffer::decRef() {
  if (refcount_.fetch_sub(1u, std::memory_order_release) == 1u) {
    g_live_dynbuf.destroyed.fetch_add(1, std::memory_order_relaxed);   /* ml684 */
    delete this;
  }
};

/* ml681: count the retained set. eligible vs ineligible is the discriminator; min/max
 * will_free_at shows whether the tail is fenced by one burst or spread across many
 * sequences. O(depth): see dyn-fast below for why this must not run per rename. */
uint64_t
DynamicBuffer::walkCensus(uint64_t coherent_seq_id) {
  uint64_t en = 0, eb = 0, in_n = 0, in_b = 0, lo = ~0ull, hi = 0, dup = 0;
  const void *prev_seen[8] = {nullptr};
  unsigned pi = 0;
  for (const auto &e : fifo) {
    uint64_t bytes = e.allocation.ptr() ? e.allocation->census_bytes_ : 0;
    if (e.will_free_at <= coherent_seq_id) { en++; eb += bytes; }
    else                                   { in_n++; in_b += bytes; }
    if (e.will_free_at < lo) lo = e.will_free_at;
    if (e.will_free_at > hi) hi = e.will_free_at;
    for (unsigned k = 0; k < 8; k++)
      if (prev_seen[k] && prev_seen[k] == (const void *)e.allocation.ptr()) { dup++; break; }
    prev_seen[pi++ & 7] = (const void *)e.allocation.ptr();
  }
  if (census_id_ < DYN_CENSUS_SLOTS) {
    DynStat &st = g_dyn_stats[census_id_];
    st.depth.store(fifo.size(), std::memory_order_relaxed);
    st.eligible_n.store(en, std::memory_order_relaxed);
    st.eligible_bytes.store(eb, std::memory_order_relaxed);
    st.inelig_n.store(in_n, std::memory_order_relaxed);
    st.inelig_bytes.store(in_b, std::memory_order_relaxed);
    st.wfa_min.store(lo == ~0ull ? 0 : lo, std::memory_order_relaxed);
    st.wfa_max.store(hi, std::memory_order_relaxed);
    if (dup) st.dup_ptrs.fetch_add(dup, std::memory_order_relaxed);
  }
  return en;
}

/* MADEIRA (dyn-fast): on by default; off: env.MADEIRA_DXMT_DYN_FAST = 0.
 *
 * Two costs of the old path, both measured in player logs (0.3.4 and 0.3.6):
 *
 * 1. allocate() walked every retired name on EVERY rename, only to fill the [dyn-census]
 *    table and count the GPU-complete ones. A game that renames one constant buffer per
 *    draw has thousands of names in flight (Euro Truck Simulator 2: depth 2872, max
 *    7251), so a frame costs renames x depth. [cpu-split] put 45 to 63% of ALL its
 *    running samples in that loop, 21% in Resident Evil 2, 13% in Skyrim SE.
 *
 * 2. Only 64 GPU-complete names were kept, whatever the game uses. Euro Truck Simulator 2
 *    made 82,380,054 new Metal buffers in one 22-minute run and reused 4%.
 *
 * MADEIRA_DXMT_DYN_FAST answers 1: the count is O(1). Which names are kept, dropped and
 * handed out is exactly what the walk decided (check-dxmt-dyn-fast.py compares them call by
 * call), so it is on for every game.
 *
 * MADEIRA_DXMT_DYN_RESERVE = 1 answers 2: a buffer keeps as many finished names as it renames
 * between two GPU completions (times 1.5), at most DYN_RESERVE_BUF_BYTES for one buffer and
 * DYN_RESERVE_ALL_BYTES over all of them on top of the 64. That is memory other games may not
 * have to spare, so it is off unless the game's own config turns it on; off, a game that would
 * gain says so once ([off-fix], dynLost below). */
static bool
dynFast() {
  static const bool on = [] {
    const bool v = env::getEnvVar("MADEIRA_DXMT_DYN_FAST") != "0";
    ERR("[dyn-fast] ", v ? "on" : "off", " (no walk over retired dynamic buffers per rename; off: env.MADEIRA_DXMT_DYN_FAST = 0)");
    return v;
  }();
  return on;
}

static bool
dynReserveOn() {
  static const bool on = [] {
    const bool v = env::getEnvVar("MADEIRA_DXMT_DYN_RESERVE") == "1";
    if (v)
      ERR("[dyn-reserve] on (busy dynamic buffers keep up to 48 MB more finished copies; off: env.MADEIRA_DXMT_DYN_RESERVE = 0)");
    return v;
  }();
  return on;
}

/* A new buffer was made for one that was thrown away before. Log only: 5 times in a row 4,096 of them
 * within 2 seconds (Euro Truck Simulator 2 makes 62,000 a second) is a game the reserve is for. */
static void
dynLost() {
  static std::atomic<uint64_t> lost{0};
  static std::atomic<int64_t> last{0};
  static std::atomic<uint32_t> busy{0};
  if ((lost.fetch_add(1, std::memory_order_relaxed) + 1) % 4096)
    return;
  const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  if (now - last.exchange(now, std::memory_order_relaxed) > 2000)
    busy.store(0, std::memory_order_relaxed);
  else if (busy.fetch_add(1, std::memory_order_relaxed) + 1 == 5)
    ERR("[off-fix] the game remakes more than 2000 thrown-away Direct3D buffers a second "
        "(env.MADEIRA_DXMT_DYN_RESERVE = 1 keeps up to 48 MB more of them for reuse)");
}

static constexpr uint32_t DYN_KEEP_ELIGIBLE = 64;
static constexpr uint64_t DYN_RESERVE_BUF_BYTES = 16ull << 20;
static constexpr uint64_t DYN_RESERVE_ALL_BYTES = 48ull << 20;
static std::atomic<uint64_t> g_dyn_reserved{0};

/* Bytes this buffer may keep beyond the fixed 64, taken from the shared budget. */
uint32_t
DynamicBuffer::dynReserve(uint64_t coherent_seq_id, uint64_t length) {
  if (coherent_seq_id != burst_seq_) {
    burst_seq_ = coherent_seq_id;
    demand_ = std::max(burst_, demand_ - demand_ / 8);
    burst_ = 0;
    uint64_t want = uint64_t(demand_) + demand_ / 2;
    if (length)
      want = std::min<uint64_t>(want, DYN_RESERVE_BUF_BYTES / length);
    const uint64_t want_bytes = want > DYN_KEEP_ELIGIBLE ? (want - DYN_KEEP_ELIGIBLE) * length : 0;
    if (want_bytes <= reserved_bytes_) {
      g_dyn_reserved.fetch_sub(reserved_bytes_ - want_bytes, std::memory_order_relaxed);
      reserved_bytes_ = want_bytes;
    } else {
      const uint64_t more = want_bytes - reserved_bytes_;
      if (g_dyn_reserved.fetch_add(more, std::memory_order_relaxed) + more <= DYN_RESERVE_ALL_BYTES)
        reserved_bytes_ = want_bytes;
      else
        g_dyn_reserved.fetch_sub(more, std::memory_order_relaxed);
    }
    reserve_ = length ? uint32_t(DYN_KEEP_ELIGIBLE + reserved_bytes_ / length) : DYN_KEEP_ELIGIBLE;
  }
  burst_++;
  return reserve_;
}

DynamicBuffer::~DynamicBuffer() {
  g_dyn_reserved.fetch_sub(reserved_bytes_, std::memory_order_relaxed);
}

void
DynamicBuffer::popFront() {
  fifo.pop_front();
  if (disorder_)
    disorder_--;
}

void
DynamicBuffer::pushBack(Rc<BufferAllocation> &&allocation, uint64_t will_free_at) {
  /* A command list released on another thread can bring a sequence read a moment ago. Until the
   * entries before it are gone the queue is out of order and allocate() counts by walking. */
  if (!fifo.empty() && fifo.back().will_free_at > will_free_at)
    disorder_ = fifo.size();
  fifo.push_back(QueueEntry{.allocation = std::move(allocation), .will_free_at = will_free_at});
}

Rc<BufferAllocation>
DynamicBuffer::allocate(uint64_t coherent_seq_id, bool *out_minted_fresh) {
  std::lock_guard<dxmt::mutex> lock(mutex_);
  /* ml685 TRIM REGRET: did we release something and then immediately have to
   * allocate again? That -- not the raw churn count -- is what says the 64-entry
   * reserve is too tight. Cleared every call, set only by an actual trim. */
  const bool was_trimmed = trimmed_last_;
  trimmed_last_ = false;
  Rc<BufferAllocation> ret;
  for (;;) {
    if (fifo.empty()) {
      break;
    }
    auto entry = fifo.front();
    if (entry.will_free_at > coherent_seq_id) {
      break;
    }
    ret = std::move(entry.allocation);
    popFront();
    break;
  }
  /* ml681: walk the retained set while we already hold the lock. eligible vs
   * ineligible is the discriminator; min/max will_free_at shows whether the
   * tail is fenced by one burst or spread across many sequences. */
  /* ml685 DESIGN BUG, found by accident: this whole block -- INCLUDING THE TRIM
   * -- used to sit behind `census_id_ < DYN_CENSUS_SLOTS`. Allocator behaviour
   * was therefore decided by whether an object happened to fit in a DIAGNOSTIC
   * table. With the table at 512 the trim only ever saw tiny constant buffers,
   * freed nothing, and I read that as "nothing to free". Raising the table to
   * 8192 for observability silently switched the trim on for the instances that
   * held ~1GB, which is the entire reason memory dropped.
   *
   * The walk and the trim now run for EVERY instance; only the statistics are
   * gated. Behaviour must never depend on diagnostic capacity. */
  const uint64_t dyn_length = buffer ? buffer->length() : 0;
  const uint32_t keep_cap = dynKeepCapFor(dyn_length);   /* dyn-keep-mb, 0 = off */
  uint32_t keep_mode = dynKeepFor(dyn_length);
  if (keep_cap && keep_mode > keep_cap)
    keep_mode = keep_cap;
  if (const uint32_t keep = keep_mode) {
    /* DXMT_DYN_KEEP: fifo is in non-decreasing will_free_at order, so
     * dropping from the front while the front is GPU-complete never touches a fenced
     * entry; O(dropped), no walk. */
    uint64_t freed = 0, freed_n = 0;
    while (fifo.size() > keep && fifo.front().will_free_at <= coherent_seq_id) {
      const QueueEntry &f = fifo.front();
      freed += f.allocation.ptr() ? f.allocation->census_bytes_ : 0;
      freed_n++;
      popFront();
    }
    if (freed_n) {
      trimmed_last_ = true;
      g_trim_total_n.fetch_add(freed_n, std::memory_order_relaxed);
      g_trim_total_bytes.fetch_add(freed, std::memory_order_relaxed);
    }
    if (census_id_ < DYN_CENSUS_SLOTS)
      g_dyn_stats[census_id_].depth.store(fifo.size(), std::memory_order_relaxed);
  } else {
    /* ml681 SAFE TRIM. Release only entries the GPU has demonstrably finished
     * with (will_free_at <= coherent_seq_id), and only the surplus beyond a
     * working reserve. Stopping at the first ineligible entry is what makes this safe.
     *
     * A blanket depth cap would be a use-after-free: an entry whose
     * will_free_at still exceeds coherent_seq_id can be in GPU use right now. */
    const bool stats = census_id_ < DYN_CENSUS_SLOTS;
    const uint64_t reserve = keep_cap ? std::min(keep_cap, DYN_KEEP_ELIGIBLE)          /* dyn-keep-mb */
                          : dynReserveOn() ? dynReserve(coherent_seq_id, dyn_length) : DYN_KEEP_ELIGIBLE;
    /* dyn-fast: in an ordered queue "more than `reserve` entries are GPU-complete" is exactly
     * "entry [reserve] is GPU-complete", so nothing has to be counted. */
    const bool ordered = dynFast() && !disorder_;
    uint64_t drop = 0;
    if (!ordered) {
      const uint64_t en = walkCensus(coherent_seq_id);
      drop = en > reserve ? en - reserve : 0;
    } else if (stats && coherent_seq_id >= walked_at_ + 30) {
      walked_at_ = coherent_seq_id;   /* the [dyn-census] table, at the pace it is printed */
      walkCensus(coherent_seq_id);
    }
    uint64_t freed = 0, freed_n = 0;
    while (ordered ? fifo.size() > reserve && fifo[reserve].will_free_at <= coherent_seq_id
                   : drop > freed_n && !fifo.empty()) {
      const QueueEntry &f = fifo.front();
      if (f.will_free_at > coherent_seq_id) break;   /* never touch fenced */
      freed += f.allocation.ptr() ? f.allocation->census_bytes_ : 0;
      freed_n++;
      popFront();
    }
    if (freed_n) {
      trimmed_last_ = true;                  /* ml685: for trim-regret */
      if (!keep_cap && !dynReserveOn())
        lost_ += freed_n;
      g_trim_total_n.fetch_add(freed_n, std::memory_order_relaxed);
      g_trim_total_bytes.fetch_add(freed, std::memory_order_relaxed);
      if (stats) {
        DynStat &st = g_dyn_stats[census_id_];
        st.trimmed_n.fetch_add(freed_n, std::memory_order_relaxed);
        st.trimmed_bytes.fetch_add(freed, std::memory_order_relaxed);
      }
    }
  }

  /* ml684: report on SEQUENCE ADVANCEMENT, not only on memory high-water marks.
   * Every prior census fired on a rising HWM, so once the footprint plateaued
   * near jetsam the reports stopped -- exactly when the retained set was most
   * interesting. Sampling on the fence means the burst is observed while it is
   * happening. */
  {
    static std::atomic<uint64_t> last_reported{0};
    uint64_t lr = last_reported.load(std::memory_order_relaxed);
    if (coherent_seq_id >= lr + 30 &&
        last_reported.compare_exchange_strong(lr, coherent_seq_id, std::memory_order_relaxed))
      mem_census_report("seq");
  }

  /* ml680 */
  g_mem_census.dyn_seq_coherent.store(coherent_seq_id, std::memory_order_relaxed);
  g_mem_census.dyn_fifo_depth.store(fifo.size(), std::memory_order_relaxed);
  {
    uint64_t d = fifo.size(), mx = g_mem_census.dyn_fifo_depth_max.load(std::memory_order_relaxed);
    while (d > mx && !g_mem_census.dyn_fifo_depth_max.compare_exchange_weak(mx, d, std::memory_order_relaxed)) {}
    uint64_t cur = g_mem_census.dyn_seq_current.load(std::memory_order_relaxed);
    if (cur > coherent_seq_id) {
      uint64_t lag = cur - coherent_seq_id, lm = g_mem_census.dyn_seq_lag_max.load(std::memory_order_relaxed);
      while (lag > lm && !g_mem_census.dyn_seq_lag_max.compare_exchange_weak(lm, lag, std::memory_order_relaxed)) {}
    }
  }
  if (out_minted_fresh)
    *out_minted_fresh = !ret.ptr();
  if (!ret.ptr()) {
    g_mem_census.dyn_reuse_miss.fetch_add(1, std::memory_order_relaxed);
    if (lost_) {
      lost_--;
      dynLost();
    }
    if (was_trimmed) g_trim_regret.fetch_add(1, std::memory_order_relaxed);   /* ml685 */
    if (census_id_ < DYN_CENSUS_SLOTS) g_dyn_stats[census_id_].reuse_miss.fetch_add(1, std::memory_order_relaxed);
    ret = buffer->allocate(flags_, "DynamicBuffer::allocate");
  } else {
    g_mem_census.dyn_reuse_hit.fetch_add(1, std::memory_order_relaxed);
    if (census_id_ < DYN_CENSUS_SLOTS) {
      g_dyn_stats[census_id_].reuse_hit.fetch_add(1, std::memory_order_relaxed);
      g_dyn_stats[census_id_].pops.fetch_add(1, std::memory_order_relaxed);
    }
  }
  return ret;
}

void
DynamicBuffer::updateImmediateName(uint64_t current_seq_id, Rc<BufferAllocation> &&allocation, uint32_t suballocation, bool owned_by_command_list) {
  std::lock_guard<dxmt::mutex> lock(mutex_);
  g_mem_census.dyn_seq_current.store(current_seq_id, std::memory_order_relaxed);   /* ml680 */
  if (!owned_by_command_list_ && census_id_ < DYN_CENSUS_SLOTS)
    g_dyn_stats[census_id_].push_update.fetch_add(1, std::memory_order_relaxed);   /* ml681 */
  if (!owned_by_command_list_)
    pushBack(std::move(name_), current_seq_id);
  name_ = std::move(allocation);
  name_suballocation_ = suballocation;
  owned_by_command_list_ = owned_by_command_list;
}

void
DynamicBuffer::recycle(uint64_t current_seq_id, Rc<BufferAllocation> &&allocation) {
  std::lock_guard<dxmt::mutex> lock(mutex_);
  if (owned_by_command_list_) {
    if (name_.ptr() == allocation.ptr()) {
      owned_by_command_list_ = false;
      auto _ = std::move(allocation);
      return;
    }
  }
  if (census_id_ < DYN_CENSUS_SLOTS)
    g_dyn_stats[census_id_].push_recycle.fetch_add(1, std::memory_order_relaxed);   /* ml681 */
  pushBack(std::move(allocation), current_seq_id);
}

uint32_t
DynamicBuffer::nextSuballocation() {
  /* madeira [replay-slots]: after ExecuteCommandList the current name is the command list's own allocation. A list that
   * can run again writes the same slots again, so the immediate context must not hand out the slots after them. 0 makes
   * the caller take a new allocation, until the list gives this one back (recycle). From Mullion 999f30a (dttdrv,
   * LGPL-2.1-or-later), reworked. MADEIRA_DXMT_REPLAY_SLOTS=1 turns it on; off: as before. */
  static const bool replay_slots = env::getEnvVar("MADEIRA_DXMT_REPLAY_SLOTS") == "1";
  if (replay_slots) {
    std::lock_guard<dxmt::mutex> lock(mutex_);
    if (owned_by_command_list_)
      return 0;
  }
  if (name_->hasSuballocatoin(name_suballocation_ + 1)) {
    return ++name_suballocation_;
  }
  return 0;
}

DynamicLinearTexture::DynamicLinearTexture(Texture *texture, Flags<TextureAllocationFlag> flags) :
    texture(texture),
    flags_(flags),
    name_(texture->current()) {}

void
DynamicLinearTexture::incRef() {
  refcount_.fetch_add(1u, std::memory_order_acquire);
};

void
DynamicLinearTexture::decRef() {
  if (refcount_.fetch_sub(1u, std::memory_order_release) == 1u)
    delete this;
};

Rc<TextureAllocation>
DynamicLinearTexture::allocate(uint64_t coherent_seq_id) {
  std::lock_guard<dxmt::mutex> lock(mutex_);
  Rc<TextureAllocation> ret;
  for (;;) {
    if (fifo.empty()) {
      break;
    }
    auto entry = fifo.front();
    if (entry.will_free_at > coherent_seq_id) {
      break;
    }
    ret = std::move(entry.allocation);
    fifo.pop_front();
    break;
  }
  if (!ret.ptr())
    ret = texture->allocate(flags_);
  return ret;
}

void
DynamicLinearTexture::updateImmediateName(uint64_t current_seq_id, Rc<TextureAllocation> &&allocation, bool owned_by_command_list) {
  std::lock_guard<dxmt::mutex> lock(mutex_);
  if (!owned_by_command_list_)
    fifo.push_back(QueueEntry{.allocation = std::move(name_), .will_free_at = current_seq_id});
  name_ = std::move(allocation);
  owned_by_command_list_ = owned_by_command_list;
}

void
DynamicLinearTexture::recycle(uint64_t current_seq_id, Rc<TextureAllocation> &&allocation) {
  std::lock_guard<dxmt::mutex> lock(mutex_);
  if (owned_by_command_list_) {
    if (name_.ptr() == allocation.ptr()) {
      owned_by_command_list_ = false;
      auto _ = std::move(allocation);
      return;
    }
  }
  fifo.push_back(QueueEntry{.allocation = std::move(allocation), .will_free_at = current_seq_id});
}

} // namespace dxmt
