#pragma once

// clang-format off
/* tasuki-io-binding/1
# Claims one of the stack's TCP listeners so the checker can count them; the
# application constructs UpdateServer itself, with the same port.
compatible: tasuki/ota-tcp
description: The OTA upload service's TCP listener (net::UpdateServer).
properties:
  port: {type: int, default: 1001, min: 1, max: 65535}
consumes:
  net: {interface: ip, shared: true}
*/
// clang-format on

#include "tcp_server.h"
#include "update/protocol.h"

namespace tasuki::net {


  // Optional TCP adapter; separate from the text console, one client only.
  // Poll in the same scheduler context as Service/TcpServer. Disconnection
  // aborts unfinished work; no transport automatically enables updating.
  class UpdateServer {
   public:
    UpdateServer(Service& network, update::Engine& engine,
                 update::Reboot reboot = {}, std::uint16_t port = 1001)
        : server_(network, port), engine_(engine), protocol_(engine, reboot) {}

    void poll();
    void stop();

   private:
    TcpServer server_;
    update::Engine& engine_;
    update::Protocol protocol_;
    std::uint32_t connection_ = 0;
  };


}  // namespace tasuki::net
