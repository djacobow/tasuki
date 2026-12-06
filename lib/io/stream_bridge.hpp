#pragma once

// clang-format off
/* tasuki-io-binding/1
# Copies bytes both ways between two byte-stream ports (io::StreamBridge
# below): a TCP listener to a UART is ser2net.
compatible: tasuki/stream-bridge
description: Joins two byte-stream ports, copying bytes both ways.
driver:
  type: tasuki::io::StreamBridge
  header: io/stream_bridge.hpp
  init: "{$a.device, $b.device}"
consumes:
  a: {interface: stream}
  b: {interface: stream}
*/
// clang-format on

#include <algorithm>
#include <array>
#include <cstdint>
#include <string_view>

#include "io/stream.hpp"

namespace tasuki::io {


  // Each tick moves what one side has buffered to the other, in writes of
  // at most 512 bytes that fit the destination now (writes are atomic, so a
  // chunk is either sent or left for the next tick). Bytes wait in the
  // source's buffer while the destination is full or disconnected, so
  // nothing is lost by the bridge itself; the source drops input only when
  // its own buffer fills. Task context (the io runtime's tick).
  class StreamBridge {
   public:
    static constexpr std::size_t kChunk = 512;

    StreamBridge(const stream::Stream& a, const stream::Stream& b)
        : a_(a), b_(b) {}

    void tick(std::uint64_t) {
      a_to_b_ += Move(a_, b_);
      b_to_a_ += Move(b_, a_);
    }

    std::uint64_t a_to_b() const { return a_to_b_; }

    std::uint64_t b_to_a() const { return b_to_a_; }

   private:
    static std::size_t Move(const stream::Stream& from,
                            const stream::Stream& to) {
      std::size_t moved = 0;
      for (int i = 0; i < 4; ++i) {
        const auto bytes = from.peek();
        const std::size_t size =
            std::min({bytes.size(), to.writable(), kChunk});
        if (size == 0 || to.connection() == 0) {
          break;
        }
        if (!to.write(std::string_view{bytes.data(), size})) {
          break;
        }
        from.consume(size);
        moved += size;
      }
      return moved;
    }

    stream::Stream a_, b_;
    std::uint64_t a_to_b_ = 0, b_to_a_ = 0;
  };


}  // namespace tasuki::io
