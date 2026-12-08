#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

// Byte streams (docs/spec/io.md, "Byte streams"): UARTs, USB CDC and TCP
// listeners provide them; consoles, serial devices and bridges consume them
// without knowing which kind of port they have.
namespace tasuki::io::stream {


  struct Counters {
    std::uint64_t rx_bytes = 0, tx_bytes = 0;
    std::uint32_t rx_dropped = 0;   // input bytes lost to a full buffer
    std::uint32_t tx_dropped = 0;   // writes refused for lack of room
    std::uint32_t line_errors = 0;  // framing, overrun, parity
  };

  // What the console does with a diagnostic log line a port has no room for
  // (docs/spec/io.md, IO-015-03): it is lost on that port only, never waited
  // for. drop: quietly. mark: then, when there is room, "<< N bytes dropped
  // >>" where the lines were.
  enum class Overflow : std::uint8_t { drop, mark };

  // A port's delivery policy, set by its node (`overflow`), and its reply
  // budget: how much output room a console session waits for before taking
  // its next command, and the most one command's synchronous reply may write
  // (docs/spec/io.md, IO-015-17). Providers set it from their transmit
  // buffer: half of it, at most their largest write.
  struct Delivery {
    Overflow overflow = Overflow::mark;
    std::uint16_t reply_budget = 512;
  };

  // A byte stream as a copyable, non-owning handle.
  //
  // Admission: task context only. Providers buffer input in their interrupts
  //   or network callbacks; nothing here waits.
  // Input: peek() is the oldest unread bytes, contiguous (possibly fewer than
  //   are buffered); consume(n) releases n of them. A full input buffer
  //   drops new bytes and counts them; the sender is never blocked.
  //   readable() is how many bytes are buffered: a provider whose
  //   counters() can report rx_dropped supplies it, so the console can
  //   discard exactly what was held when input was lost (IO-015-18);
  //   without it, readable() is what peek() shows.
  // Output: write(pieces) copies every piece before returning, or none of
  //   them (a log line is never split); false when they do not fit now.
  //   write(pieces, connection) writes only while that connection is still
  //   current, checked by the provider as it commits the bytes (a USB reset
  //   can land between a check and the write); 0 means whichever is
  //   connected.
  //   writable() is the most one write can take now; room_for(n) asks
  //   whether n bytes fit.
  // Connections: connection() is 0 while nothing is connected, and a new
  //   value on every connection, link reset or reconfiguration. Buffers are
  //   flushed at a change, so a consumer seeing a new connection starts
  //   afresh.
  // echo: the far end is a terminal that expects the device to echo what is
  //   typed (UART, USB); false where the client echoes locally (TCP).
  // overflow: what the console does with a diagnostic line this stream has
  //   no room for (Overflow above).
  // Lifetime: the provider outlives every handle.
  class Stream {
   public:
    struct Operations {
      std::span<const char> (*peek)(void*, std::size_t);
      void (*consume)(void*, std::size_t, std::size_t);
      bool (*write)(void*, std::size_t, std::span<const std::string_view>,
                    std::uint32_t connection);
      std::size_t (*writable)(void*, std::size_t);
      std::uint32_t (*connection)(void*, std::size_t);
      Counters (*counters)(void*, std::size_t);
      bool echo;
      std::size_t (*readable)(void*, std::size_t) = nullptr;
    };

    constexpr Stream() = default;

    constexpr Stream(void* owner, std::size_t index,
                     const Operations* operations, Delivery delivery = {})
        : owner_(owner),
          index_(index),
          operations_(operations),
          delivery_(delivery) {}

    std::span<const char> peek() const {
      return operations_ ? operations_->peek(owner_, index_)
                         : std::span<const char>{};
    }

    std::size_t readable() const {
      if (!operations_) {
        return 0;
      }
      return operations_->readable ? operations_->readable(owner_, index_)
                                   : operations_->peek(owner_, index_).size();
    }

    void consume(std::size_t size) const {
      if (operations_) {
        operations_->consume(owner_, index_, size);
      }
    }

    bool write(std::span<const std::string_view> pieces,
               std::uint32_t connection = 0) const {
      return operations_ &&
             operations_->write(owner_, index_, pieces, connection);
    }

    bool write(std::string_view text, std::uint32_t connection = 0) const {
      const std::array<std::string_view, 1> pieces{text};
      return write(pieces, connection);
    }

    std::size_t writable() const {
      return operations_ ? operations_->writable(owner_, index_) : 0;
    }

    Overflow overflow() const { return delivery_.overflow; }

    std::size_t reply_budget() const { return delivery_.reply_budget; }

    // Whether one write() of this many bytes would be taken now.
    bool room_for(std::size_t bytes) const { return writable() >= bytes; }

    std::uint32_t connection() const {
      return operations_ ? operations_->connection(owner_, index_) : 0;
    }

    Counters counters() const {
      return operations_ ? operations_->counters(owner_, index_) : Counters{};
    }

    bool echo() const { return operations_ && operations_->echo; }

    explicit constexpr operator bool() const { return operations_ != nullptr; }

   private:
    void* owner_ = nullptr;
    std::size_t index_ = 0;
    const Operations* operations_ = nullptr;
    Delivery delivery_{};
  };

  // Input buffering from one interrupt (producer) to one task (consumer),
  // lock-free. push() never waits: a full ring drops the byte and counts it.
  // clear() is the task's, at a connection change, while the producer is idle
  // or its stale bytes no longer matter.
  template <std::size_t N>
  class Ring {
    static_assert(N >= 2 && (N & (N - 1)) == 0, "a power of two");

   public:
    bool push(char byte) {
      const auto head = head_.load(std::memory_order_relaxed);
      if (head - tail_.load(std::memory_order_acquire) == N) {
        dropped_.fetch_add(1, std::memory_order_relaxed);
        return false;
      }
      bytes_[head % N] = byte;
      head_.store(head + 1, std::memory_order_release);
      return true;
    }

    std::span<const char> peek() const {
      const auto tail = tail_.load(std::memory_order_relaxed);
      const auto head = head_.load(std::memory_order_acquire);
      const std::size_t start = tail % N;
      const std::size_t count = head - tail;
      const std::size_t run = count < N - start ? count : N - start;
      return {bytes_.data() + start, run};
    }

    void consume(std::size_t size) {
      const auto tail = tail_.load(std::memory_order_relaxed);
      const auto head = head_.load(std::memory_order_acquire);
      const std::size_t count = head - tail;
      tail_.store(tail + (size < count ? size : count),
                  std::memory_order_release);
    }

    void clear() {
      tail_.store(head_.load(std::memory_order_acquire),
                  std::memory_order_release);
    }

    // Bytes buffered (the consumer's view).
    std::size_t size() const {
      return head_.load(std::memory_order_acquire) -
             tail_.load(std::memory_order_relaxed);
    }

    // Bytes push() can take now (the producer's view).
    std::size_t space() const {
      return N - (head_.load(std::memory_order_relaxed) -
                  tail_.load(std::memory_order_acquire));
    }

    std::uint32_t dropped() const {
      return dropped_.load(std::memory_order_relaxed);
    }

   private:
    std::array<char, N> bytes_{};
    std::atomic<std::size_t> head_{0}, tail_{0};
    std::atomic<std::uint32_t> dropped_{0};
  };


}  // namespace tasuki::io::stream
