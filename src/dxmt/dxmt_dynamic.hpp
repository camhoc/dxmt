#pragma once
#include "dxmt_buffer.hpp"
#include "dxmt_texture.hpp"
#include <deque>

namespace dxmt {

class DynamicBuffer {
public:
  void incRef();
  void decRef();

  // out_minted_fresh, when given, reports whether the FIFO had nothing retired
  // to hand back and a new allocation had to be minted. Worth distinguishing
  // because the two outcomes differ in CONTENT, not just in cost: a recycled
  // allocation still holds the bytes it was last written with, while a fresh
  // one comes up zeroed. Anything that reads such a buffer before its upload
  // lands therefore renders last frame's data in the recycled case and nothing
  // at all in the fresh case, so the fresh rate bounds how often that class of
  // mistake can be visible.
  Rc<BufferAllocation> allocate(uint64_t coherent_seq_id, bool *out_minted_fresh = nullptr);
  void updateImmediateName(uint64_t current_seq_id, Rc<BufferAllocation> &&allocation, uint32_t suballocation, bool owned_by_command_list);
  void recycle(uint64_t current_seq_id, Rc<BufferAllocation> &&allocation);
  uint32_t nextSuballocation();

  Rc<BufferAllocation>
  immediateName() {
    return name_;
  }

  uint32_t
  immediateSuballocation() {
    return name_suballocation_;
  }

  void *
  immediateMappedMemory() {
    return name_->mappedMemory(name_suballocation_);
  }

  DynamicBuffer(Buffer *buffer, Flags<BufferAllocationFlag> flags);
  ~DynamicBuffer();

  struct QueueEntry {
    Rc<BufferAllocation> allocation;
    uint64_t will_free_at;
  };

  /**
   * readonly
   */
  Buffer *buffer;

private:
  Flags<BufferAllocationFlag> flags_;
  std::atomic<uint32_t> refcount_ = {0u};
  /* ml681: a deque, not a queue, purely so the retained set can be WALKED --
   * eligible vs ineligible cannot be separated without iterating, and that
   * distinction is the whole question. FIFO discipline is unchanged
   * (push_back / pop_front). */
  std::deque<QueueEntry> fifo;
public:
  uint32_t census_id_ = 0;      /* ml681: index into the per-instance stats */
private:
  dxmt::mutex mutex_;
  Rc<BufferAllocation> name_;
  uint32_t name_suballocation_ = 0;
  bool owned_by_command_list_ = false;
  bool trimmed_last_ = false;      /* ml685: trim-regret latch */

  /* MADEIRA (dyn-fast): how many finished names are worth keeping. All under mutex_. */
  uint64_t walkCensus(uint64_t coherent_seq_id);
  uint32_t dynReserve(uint64_t coherent_seq_id, uint64_t length);
  uint64_t walked_at_ = 0;         /* sequence of the last statistics walk */
  uint64_t burst_seq_ = 0;         /* completion the current count belongs to */
  uint64_t reserved_bytes_ = 0;    /* held from the shared budget */
  uint32_t burst_ = 0;             /* renames since that completion */
  uint32_t demand_ = 0;            /* recent peak of burst_, decays by 1/8 */
  uint32_t reserve_ = 64;
  void popFront();
  void pushBack(Rc<BufferAllocation> &&allocation, uint64_t will_free_at);
  uint64_t disorder_ = 0;          /* front entries to go before the queue is in order again, 0 = it is */
  uint64_t lost_ = 0;              /* names thrown away and not made again yet, for [off-fix] */
};

class DynamicLinearTexture {
public:
  void incRef();
  void decRef();

  Rc<TextureAllocation> allocate(uint64_t coherent_seq_id);
  void updateImmediateName(uint64_t current_seq_id, Rc<TextureAllocation> &&allocation, bool owned_by_command_list);
  void recycle(uint64_t current_seq_id, Rc<TextureAllocation> &&allocation);

  Rc<TextureAllocation>
  immediateName() {
    return name_;
  };

  void *
  mappedMemory() {
    return name_->mappedMemory;
  }

  DynamicLinearTexture(Texture *buffer, Flags<TextureAllocationFlag> flags);

  struct QueueEntry {
    Rc<TextureAllocation> allocation;
    uint64_t will_free_at;
  };
  /**
   * readonly
   */
  Texture *texture;

private:
  Flags<TextureAllocationFlag> flags_;
  std::atomic<uint32_t> refcount_ = {0u};
  std::deque<QueueEntry> fifo;
  dxmt::mutex mutex_;
  Rc<TextureAllocation> name_;
  bool owned_by_command_list_ = false;
};

} // namespace dxmt
