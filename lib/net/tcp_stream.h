#pragma once

// clang-format off
/* tasuki-io-binding/1
# A TCP listener as a byte stream (net::TcpStream below): one client at a
# time (a second is reset), a new connection number per client. One node per
# port.
compatible: tasuki/lwip-tcp
description: A TCP listening port over the lwIP Ethernet service, as a byte stream.
driver:
  type: tasuki::net::TcpStream
  header: net/tcp_stream.h
  init: "{$port}"
properties:
  port: {type: int, required: true, min: 1, max: 65535}
consumes:
  net: {interface: ip, shared: true}
provides:
  stream:
    interface: stream
    capabilities: {rx_buffer: 4096 bytes, tx_buffer: 8192 bytes, max_write: 8192 bytes, connections: transient, echo: false}
*/
// clang-format on

#include <array>
#include <string_view>

#include "io/stream.hpp"
#include "tcp_server.h"

namespace tasuki::net {


  // net::TcpServer as an io::stream::Stream. tick() runs the listener (lwIP
  // task context, as the network service's poll). connection() is 0 with no
  // client, else the server's connection count; peek/consume/write map onto
  // the server's buffers (all-or-nothing writes). Clients echo locally, so
  // the port does not ask for device echo.
  class TcpStream {
   public:
    explicit TcpStream(std::uint16_t port) : server_(port) {}

    // Its reply budget: half its 8 KiB transmit buffer.
    io::stream::Stream stream() {
      return {this, 0, &kOperations, {.reply_budget = 4096}};
    }

    void tick(std::uint64_t) { server_.poll(); }

    void deinit() { server_.stop(); }

   private:
    static TcpStream& Self(void* owner) {
      return *static_cast<TcpStream*>(owner);
    }

    static const io::stream::Stream::Operations kOperations;

    TcpServer server_;
    std::uint64_t rx_bytes_ = 0, tx_bytes_ = 0;
    std::uint32_t tx_dropped_ = 0;
  };

  inline const io::stream::Stream::Operations TcpStream::kOperations{
      [](void* owner, std::size_t) {
        return TcpStream::Self(owner).server_.peek();
      },
      [](void* owner, std::size_t, std::size_t size) {
        auto& self = TcpStream::Self(owner);
        self.server_.consume(size);
        self.rx_bytes_ += size;
      },
      [](void* owner, std::size_t, std::span<const std::string_view> pieces,
         std::uint32_t connection) {
        // Connections change only in the network task (tick()), never
        // between this check and the write.
        auto& self = TcpStream::Self(owner);
        if (!self.server_.connected() ||
            (connection && connection != self.server_.connection())) {
          return false;
        }
        if (!self.server_.write(pieces)) {
          ++self.tx_dropped_;
          return false;
        }
        for (const auto piece : pieces) {
          self.tx_bytes_ += piece.size();
        }
        return true;
      },
      [](void* owner, std::size_t) {
        return TcpStream::Self(owner).server_.writable();
      },
      [](void* owner, std::size_t) {
        auto& server = TcpStream::Self(owner).server_;
        return server.connected() ? server.connection() : 0u;
      },
      [](void* owner, std::size_t) {
        const auto& self = TcpStream::Self(owner);
        io::stream::Counters counters;
        counters.rx_bytes = self.rx_bytes_;
        counters.tx_bytes = self.tx_bytes_;
        counters.tx_dropped = self.tx_dropped_ + self.server_.dropped_output();
        return counters;
      },
      false};


}  // namespace tasuki::net
