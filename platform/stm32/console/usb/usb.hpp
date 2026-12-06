#pragma once

// clang-format off
/* tasuki-io-binding/1
# The full-speed USB device's CDC-ACM port as a byte stream
# (stm32::UsbStream below). A connection starts when the host opens the port
# (the device is configured) and ends when it closes or the bus resets.
compatible: st/stm32-usb
description: STM32 USB full-speed device (DRD or OTG core) running CDC-ACM.
driver:
  # UsbStreamFor checks tx_buffer against the board's kUsbTxCapacity.
  type: tasuki::platform::stm32::UsbStreamFor<$tx_buffer>
  header: platform/stm32/console/usb/usb.hpp
  init: "{platform, {$lossy, tasuki::io::stream::Overflow::$overflow}}"
properties:
  instance: {type: instance, required: true}
  dm: {type: pin, required: true}
  dp: {type: pin, required: true}
  vbus: {type: pin, description: VBUS sense input; absent when the core needs none.}
  tx_buffer: {type: information, default: 4096 bytes, min: 1024 bytes, description: Output buffered while the host is slow; must equal the board's kUsbTxCapacity.}
  lossy: {type: bool, default: false, description: "Like a serial line: log output that finds no room (a host that is not reading) is lost, instead of being held in the log queue until it fits."}
  overflow: {type: enum, values: [hold, drop, mark], default: mark, description: "What happens to a log line this port has no room for once the log queue is nearly full: hold (wait; the logger drops new records on every port), drop (lost here only), mark (lost here, then \"<< N bytes dropped >>\" when there is room)."}
provides:
  stream:
    interface: stream
    capabilities: {rx_buffer: 512 bytes, tx_buffer: $tx_buffer, max_write: 768 bytes, connections: transient, echo: true}
*/
// clang-format on

#include <atomic>

#include "board_config.h"
#include "console/output.hpp"
#include "hal/status.h"
#include "io/stream.hpp"

namespace tasuki::platform::stm32 {
  using Platform = board::Platform;

  // The CDC-ACM port as an io::stream::Stream. The middleware's receive
  // callback (USB interrupt) pushes bytes into a ring and is flow controlled:
  // when the ring cannot take another full packet, the OUT endpoint is left
  // un-armed (the host is NAKed and retries, nothing is dropped) until the
  // task consumes enough to re-arm it. Writes are framed into
  // a double buffer the USB FIFO sends from. Each new host connection (a reset,
  // or the device becoming configured again) is a new connection number and
  // discards buffered input and output. One instance per program: the C
  // middleware routes callbacks through one pointer.
  class UsbStream {
   public:
    // delivery: the `lossy` and `overflow` properties above
    // (io::stream::Delivery).
    explicit UsbStream(Platform& platform, io::stream::Delivery delivery = {});

    ~UsbStream() { deinit(); }

    UsbStream(const UsbStream&) = delete;
    UsbStream& operator=(const UsbStream&) = delete;

    static constexpr const char* name() { return "usb"; }

    // Its reply budget: half the transmit buffer, at most one write.
    io::stream::Stream stream() {
      auto delivery = delivery_;
      delivery.reply_budget =
          board::kUsbTxCapacity / 2 < 768 ? board::kUsbTxCapacity / 2 : 768;
      return {this, 0, &kOperations, delivery};
    }

    hal::Status init();
    void deinit();

    // Middleware callbacks (USB interrupt). receive() returns whether the
    // ring can take another full packet; false pauses reception.
    bool receive(const std::uint8_t* bytes, std::uint32_t size);

    void complete() { output_.complete(); }

    void reset();

   private:
    struct Driver {
      bool start(const std::uint8_t* bytes, std::size_t size);
    };

    static UsbStream& Self(void* owner) {
      return *static_cast<UsbStream*>(owner);
    }

    // Task side: follows the device state into a connection number.
    std::uint32_t Connection();

    // Task side: re-arm paused reception once a full packet fits.
    void Resume();

    // Full-speed bulk packets; the ring must hold at least one.
    static constexpr std::size_t kPacketSize = 64;

    static const io::stream::Stream::Operations kOperations;

    Platform& platform_;
    io::stream::Delivery delivery_;
    io::stream::Ring<512> rx_;
    static_assert(512 >= kPacketSize, "the receive ring must hold a packet");
    Driver driver_;
    std::array<std::uint8_t, 2 * board::kUsbTxCapacity> storage_{};
    console::BufferedOutput<Platform, Driver, board::kUsbTxCapacity> output_;
    std::atomic<bool> reset_{false};
    std::atomic<std::uint32_t> rx_bytes_{0};
    std::uint32_t connection_ = 0, counter_ = 0;
    bool active_ = false, attempted_ = false;
  };

  // The generated type for a `st/stm32-usb` node: the description's
  // tx_buffer must equal the board's buffer size.
  template <std::size_t TxBuffer>
  struct UsbStreamSized {
    static_assert(TxBuffer == board::kUsbTxCapacity,
                  "board.io.yaml usb tx_buffer must equal kUsbTxCapacity");
    using type = UsbStream;
  };

  template <std::size_t TxBuffer>
  using UsbStreamFor = typename UsbStreamSized<TxBuffer>::type;

}  // namespace tasuki::platform::stm32
