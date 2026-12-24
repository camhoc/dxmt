#pragma once
#include "util_futex.hpp"
#include <atomic>
#include <cstdint>

namespace dxmt {

/* MADEIRA (WOW64_DESIGN.md, ml1070): the wait and the notify go through
 * dxmt::atomic_wait / dxmt::atomic_notify_all rather than through
 * std::atomic<uint64_t>::wait / notify_all.  The semantics are identical --
 * wait returns only once the value differs, notify happens after the store --
 * but on a PE target the standard-library pair parks on a hashed slot of a
 * 256-entry global contention table and can silently degrade to a sleep
 * ladder; see the header comment in util_futex.hpp.  DXMT_WAIT_ON_ADDRESS=0
 * puts this class back on std::atomic exactly. */
class CpuFence {
public:
  void wait(uint64_t value) {
    auto current = value_.load(std::memory_order_acquire);
    while (current < value) {
      dxmt::atomic_wait(value_, current);
      current = value_.load(std::memory_order_acquire);
    }
  }

  void signal(uint64_t value) {
    auto current = value_.load(std::memory_order_relaxed);
    do {
      if (value <= current)
        return;
    } while (!value_.compare_exchange_weak(current, value, std::memory_order_release, std::memory_order_relaxed));
    dxmt::atomic_notify_all(value_);
    /* madeira [getdata-rest]: notify_all above goes through std::atomic on the
     * 64-bit builds and does not reach a thread parked in waitFor(). The fence
     * pairs with the seq_cst increment there: either this load sees the waiter,
     * or the waiter's own load sees the new value and it does not park. */
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (timed_waiters_.load(std::memory_order_relaxed))
      futex::address_wake_all(&value_);
  }

  /* madeira [getdata-rest]: sleep until the value is reached, for at most
   * timeout_ns. One park only: it may return early, and the caller asks again.
   * Returns whether the value was reached. */
  bool waitFor(uint64_t value, uint64_t timeout_ns) {
    auto current = value_.load(std::memory_order_acquire);
    if (current >= value)
      return true;
    if (!futex::have_timed_address_wait())
      return false;
    timed_waiters_.fetch_add(1, std::memory_order_seq_cst);
    current = value_.load(std::memory_order_seq_cst);
    if (current < value)
      futex::address_wait_for(&value_, &current, sizeof(current), timeout_ns);
    timed_waiters_.fetch_sub(1, std::memory_order_relaxed);
    return value_.load(std::memory_order_acquire) >= value;
  }

  uint64_t signaledValue() {
    return value_.load(std::memory_order_acquire);
  }

  CpuFence(): value_(0) {}
  CpuFence(uint64_t initial_value): value_(initial_value) {}

private:
  std::atomic<uint64_t> value_;
  std::atomic<uint32_t> timed_waiters_ = {0u};
};
} // namespace dxmt
