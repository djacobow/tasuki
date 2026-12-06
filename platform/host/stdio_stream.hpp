#pragma once

#include <poll.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>

#include "io/stream.hpp"

namespace tasuki::platform::host {


  // The process's stdin and stdout as an io::stream::Stream, so a host program
  // runs the same console as a board (docs/spec/io.md "Byte streams").
  //
  // A reader thread copies stdin into a ring, waiting (never dropping) while
  // the ring is full; it calls no Tasuki API. EOF ends input only: the port
  // stays connected and writable, and nothing stops. Writes go to stdout
  // whole, flushed, under a mutex. Connection 1 from init(). The terminal
  // echoes typed input itself, so the port does not ask for device echo.
  // init()/deinit() start and join the reader; deinit() is safe twice.
  class StdioStream {
   public:
    StdioStream() = default;

    ~StdioStream() { deinit(); }

    StdioStream(const StdioStream&) = delete;
    StdioStream& operator=(const StdioStream&) = delete;

    io::stream::Stream stream() { return {this, 0, &kOperations}; }

    void init() {
      if (reader_.joinable()) {
        return;
      }
      active_.store(true, std::memory_order_release);
      reader_ = std::jthread([this](std::stop_token stop) { Read(stop); });
    }

    void deinit() {
      if (reader_.joinable()) {
        reader_.request_stop();
        reader_.join();
      }
    }

   private:
    // Polling with a bounded timeout lets deinit() join a blocked reader.
    void Read(std::stop_token stop) {
      while (!stop.stop_requested()) {
        pollfd fd{STDIN_FILENO, POLLIN, 0};
        const int ready = ::poll(&fd, 1, 50);
        if (ready < 0 && errno == EINTR) {
          continue;
        }
        if (ready < 0 || (ready > 0 && (fd.revents & (POLLERR | POLLNVAL)))) {
          return;
        }
        if (ready == 0) {
          continue;
        }
        char byte;
        const auto size = ::read(STDIN_FILENO, &byte, 1);
        if (size < 0 && (errno == EINTR || errno == EAGAIN)) {
          continue;
        }
        if (size <= 0) {
          return;  // EOF: input ends, the program does not
        }
        while (rx_.space() == 0 && !stop.stop_requested()) {
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        rx_.push(byte);
        rx_bytes_.fetch_add(1, std::memory_order_relaxed);
      }
    }

    static StdioStream& Self(void* owner) {
      return *static_cast<StdioStream*>(owner);
    }

    // One connection, for as long as the program runs.
    static bool Write(void* owner, std::size_t,
                      std::span<const std::string_view> pieces,
                      std::uint32_t connection) {
      auto& self = Self(owner);
      if (connection > 1) {
        return false;
      }
      std::lock_guard lock(self.output_);
      for (const auto piece : pieces) {
        std::fwrite(piece.data(), 1, piece.size(), stdout);
        self.tx_bytes_ += piece.size();
      }
      std::fflush(stdout);
      return true;
    }

    static const io::stream::Stream::Operations kOperations;

    io::stream::Ring<4096> rx_;
    std::jthread reader_;
    std::mutex output_;
    std::atomic<bool> active_{false};
    std::atomic<std::uint64_t> rx_bytes_{0};
    std::uint64_t tx_bytes_ = 0;
  };

  inline const io::stream::Stream::Operations StdioStream::kOperations{
      [](void* owner, std::size_t) {
        return StdioStream::Self(owner).rx_.peek();
      },
      [](void* owner, std::size_t, std::size_t size) {
        StdioStream::Self(owner).rx_.consume(size);
      },
      StdioStream::Write,
      [](void*, std::size_t) -> std::size_t { return 65536; },
      [](void* owner, std::size_t) -> std::uint32_t {
        return StdioStream::Self(owner).active_.load(std::memory_order_acquire)
                   ? 1
                   : 0;
      },
      [](void* owner, std::size_t) {
        auto& self = StdioStream::Self(owner);
        io::stream::Counters counters;
        counters.rx_bytes = self.rx_bytes_.load(std::memory_order_relaxed);
        counters.tx_bytes = self.tx_bytes_;
        return counters;
      },
      false};


}  // namespace tasuki::platform::host
