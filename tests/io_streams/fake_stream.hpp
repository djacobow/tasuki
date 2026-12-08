#pragma once

// A host byte-stream provider for tests: input the test types, output it
// can inspect, a bounded output buffer and connections it controls.

#include <cstdint>
#include <functional>
#include <string>

#include "io/stream.hpp"

namespace testing_streams {

  namespace stream = tasuki::io::stream;

  // Input: an Input-byte ring, and the bytes consumed from it so far.
  template <std::size_t Input>
  struct BasicFakeStream {
    stream::Ring<Input> input;
    std::size_t consumed = 0;
    std::string output;
    std::size_t capacity = 4096;  // output bytes accepted before writes fail
    // The most one write takes, as providers' writable() never exceeds
    // their largest frame.
    std::size_t max_write = static_cast<std::size_t>(-1);
    std::uint32_t connection = 1;
    bool echo = true;
    stream::Delivery delivery{};
    stream::Counters counters{};
    // Runs once at the start of the next write, then clears: lets a test
    // change the connection in the middle of the console's output.
    std::function<void()> before_write;

    stream::Stream stream() {
      return {this, 0, echo ? &kEcho : &kQuiet, delivery};
    }

    void type(std::string_view text) {
      for (const char c : text) {
        input.push(c);
      }
    }

    // A new connection: stale input is gone.
    void reconnect() {
      ++connection;
      input.clear();
    }

    static BasicFakeStream& Self(void* owner) {
      return *static_cast<BasicFakeStream*>(owner);
    }

    static bool Write(void* owner, std::size_t,
                      std::span<const std::string_view> pieces,
                      std::uint32_t connection) {
      auto& self = Self(owner);
      if (self.before_write) {
        const auto hook = std::move(self.before_write);
        self.before_write = nullptr;
        hook();
      }
      std::size_t size = 0;
      for (const auto piece : pieces) {
        size += piece.size();
      }
      if (self.connection == 0 ||
          (connection && connection != self.connection) ||
          self.output.size() + size > self.capacity || size > self.max_write) {
        ++self.counters.tx_dropped;
        return false;
      }
      for (const auto piece : pieces) {
        self.output += piece;
      }
      self.counters.tx_bytes += size;
      return true;
    }

    static constexpr stream::Stream::Operations Make(bool echo) {
      return {[](void* o, std::size_t) { return Self(o).input.peek(); },
              [](void* o, std::size_t, std::size_t n) {
                Self(o).input.consume(n);
                Self(o).consumed += n;
              },
              Write,
              [](void* o, std::size_t) {
                const auto room = Self(o).capacity - Self(o).output.size();
                return room < Self(o).max_write ? room : Self(o).max_write;
              },
              [](void* o, std::size_t) { return Self(o).connection; },
              [](void* o, std::size_t) {
                auto c = Self(o).counters;
                c.rx_dropped = Self(o).input.dropped();
                return c;
              },
              echo,
              [](void* o, std::size_t) { return Self(o).input.size(); }};
    }

    static inline const stream::Stream::Operations kEcho = Make(true),
                                                   kQuiet = Make(false);
  };

  using FakeStream = BasicFakeStream<64>;

}  // namespace testing_streams
