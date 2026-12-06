#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>
#include <utility>

#include "core/platform/platform.hpp"

namespace tasuki::console {


  struct TxCounters {
    std::uint32_t dropped_frames = 0;
    std::uint32_t errors = 0;
    std::uint64_t sent_bytes = 0;
    std::uint32_t transfers = 0;
  };

  // Task-side write()/flush() collect a complete display/log frame, then copy
  // it atomically into the filling half of caller-owned storage (DMA-accessible
  // when required by the driver). The other half belongs exclusively to the
  // asynchronous driver until completion; USB FIFO transfers can use it too.
  // Never wait for space. Driver::start(bytes, size) starts one asynchronous
  // transfer and returns bool. Its completion/error handlers call
  // complete()/error() after hardware releases the buffer. P serializes task
  // and IRQ access; neither callback may run inline from start(). All
  // objects/storage must outlive outstanding transfers.
  template <typename P, typename Driver, std::size_t Capacity,
            std::size_t FrameCapacity = 768>
  class BufferedOutput {
    static_assert(Capacity > 0 && Capacity <= 65535 && FrameCapacity > 0);

   public:
    BufferedOutput(P& platform, Driver& driver,
                   std::array<std::uint8_t, 2 * Capacity>& storage)
        : platform_(platform), driver_(driver), storage_(storage) {}

    void write(std::string_view text) {
      if (overflow_) {
        return;
      }
      if (text.size() > frame_.size() - frame_size_) {
        overflow_ = true;
        return;
      }
      std::copy(text.begin(), text.end(), frame_.begin() + frame_size_);
      frame_size_ += text.size();
    }

    tasuki::core::Status flush() {
      return flush([] { return true; });
    }

    // As flush(), but commits the frame only if still() holds, checked under
    // the guard (interrupts excluded): disconnected, and the frame dropped,
    // otherwise.
    template <typename Check>
    tasuki::core::Status flush(Check still) {
      tasuki::core::Guard guard(platform_);
      if (!still()) {
        frame_size_ = 0;
        overflow_ = false;
        return tasuki::core::Status::disconnected;
      }
      auto size = std::exchange(frame_size_, 0);
      if (std::exchange(overflow_, false) || size > Capacity - pending_) {
        ++counters_.dropped_frames;
        return tasuki::core::Status::full;
      }
      std::copy_n(frame_.begin(), size,
                  storage_.begin() + filling_ * Capacity + pending_);
      pending_ += size;
      return Start() ? tasuki::core::Status::ok
                     : tasuki::core::Status::initialization_failed;
    }

    // Wakes an idle scheduler: log records held for room can now go out.
    void complete() {
      tasuki::core::Guard guard(platform_);
      if (!active_) {
        return;
      }
      counters_.sent_bytes += active_;
      ++counters_.transfers;
      active_ = 0;
      Start();
      platform_.notify();
    }

    // A failed transfer has uncertain progress. Discard the queued tail rather
    // than sending a fragment of an old frame; subsequent frames can start
    // afresh.
    void error() {
      tasuki::core::Guard guard(platform_);
      ++counters_.errors;
      pending_ = active_ = 0;
    }

    // Transport teardown must release hardware ownership and suppress stale
    // completion callbacks before this call. Serialize against write() too.
    void discard() {
      tasuki::core::Guard guard(platform_);
      frame_size_ = pending_ = active_ = 0;
      overflow_ = false;
    }

    TxCounters counters() {
      tasuki::core::Guard guard(platform_);
      return counters_;
    }

    // Bytes one frame could take now.
    std::size_t writable() {
      tasuki::core::Guard guard(platform_);
      const std::size_t room = Capacity - pending_;
      return room < FrameCapacity ? room : FrameCapacity;
    }

    std::size_t queued() {
      tasuki::core::Guard guard(platform_);
      return pending_ + active_;
    }

   private:
    bool Start() {
      if (active_ || !pending_) {
        return true;
      }
      if (driver_.start(storage_.data() + filling_ * Capacity, pending_)) {
        active_ = std::exchange(pending_, 0);
        filling_ ^= 1;
        return true;
      }
      error();
      return false;
    }

    P& platform_;
    Driver& driver_;
    std::array<std::uint8_t, 2 * Capacity>& storage_;
    std::array<char, FrameCapacity> frame_{};
    std::size_t frame_size_ = 0;
    bool overflow_ = false;
    std::size_t filling_ = 0, pending_ = 0, active_ = 0;
    TxCounters counters_{};
  };


}  // namespace tasuki::console
