#pragma once

// clang-format off
/* tasuki-io-binding/1
# The board's console U(S)ART as a byte stream (stm32::UartStream below):
# the ST-LINK virtual COM port (USART3 on the H563 and H755, USART2 on the
# G0B1RE). Its pins, clocks, DMA and baud are set by board code (main.c);
# `baud` records them. The board's board_config.h names the HAL handle and
# interrupt (kConsoleUart, kConsoleUartIrq, kDmaIrq).
compatible: st/stm32-usart
description: The board's console USART as a byte stream; RX interrupt per byte, TX DMA.
driver:
  type: tasuki::platform::stm32::UartStream
  header: platform/stm32/console/uart.hpp
  init: "{platform, {$lossy, tasuki::io::stream::Overflow::$overflow}}"
properties:
  instance: {type: instance, required: true, enum: [USART2, USART3]}
  tx: {type: pin, required: true}
  rx: {type: pin, required: true}
  baud: {type: frequency, required: true, description: Line rate in baud (symbols per second).}
  lossy: {type: bool, default: false, description: "Like a serial line nobody may be listening to: log output that finds no room is lost, instead of holding every console port's logs to this line's rate."}
  overflow: {type: enum, values: [hold, drop, mark], default: mark, description: "What happens to a log line this port has no room for once the log queue is nearly full: hold (wait; the logger drops new records on every port), drop (lost here only), mark (lost here, then \"<< N bytes dropped >>\" when there is room)."}
provides:
  stream:
    interface: stream
    capabilities: {rx_buffer: 1024 bytes, tx_buffer: 4096 bytes, max_write: 768 bytes, connections: fixed, baud: $baud, echo: true}
*/
// clang-format on

#include "board_config.h"
#include "console/console.hpp"
#include "console/output.hpp"
#include "hal/status.h"
#include "io/stream.hpp"

namespace tasuki::platform::stm32 {
  namespace core = tasuki::core;
  using Platform = board::Platform;

  // The board's console USART as an io::stream::Stream. init() starts
  // reception; each received byte goes from the interrupt into a ring (a full
  // ring drops and counts); writes are framed into the board's DMA double
  // buffer. Connection 1 from init: a UART is always connected. One instance
  // per program: the HAL's callbacks have no context. DMA storage is
  // board-owned.
  class UartStream final {
   public:
    // delivery: the `lossy` and `overflow` properties above
    // (io::stream::Delivery).
    explicit UartStream(Platform& platform, io::stream::Delivery delivery = {});

    ~UartStream() { deinit(); }

    UartStream(const UartStream&) = delete;
    UartStream& operator=(const UartStream&) = delete;

    static constexpr const char* name() { return "uart"; }

    // Its reply budget: half the transmit buffer, at most one write.
    io::stream::Stream stream() {
      auto delivery = delivery_;
      delivery.reply_budget =
          board::kTxCapacity / 2 < 768 ? board::kTxCapacity / 2 : 768;
      return {this, 0, &kOperations, delivery};
    }

    hal::Status init();
    void deinit();

    // HAL callbacks (interrupt context).
    void received();

    void complete() { output_.complete(); }

    void error();

   private:
    struct Driver {
      bool start(const std::uint8_t* bytes, std::size_t size);
    };

    static UartStream& Self(void* owner) {
      return *static_cast<UartStream*>(owner);
    }

    void StartReceive();

    static const io::stream::Stream::Operations kOperations;

    io::stream::Delivery delivery_;
    Driver driver_;
    io::stream::Ring<1024> rx_;
    console::BufferedOutput<Platform, Driver, board::kTxCapacity> output_;
    std::uint8_t rx_byte_ = 0;
    std::atomic<std::uint32_t> line_errors_{0};
    std::atomic<std::uint32_t> rx_bytes_{0};
    bool active_ = false, attempted_ = false;
  };

  // A standalone UART console for programs without an IO description (the
  // starters): owns its UartStream and starts it at stage 1.
  template <typename Event>
  class UartConsole final : public console::Module<UartConsole<Event>, Event> {
    using Base = console::Module<UartConsole<Event>, Event>;

   public:
    explicit UartConsole(Platform& platform, const char* name = nullptr)
        : Base(name), uart_(platform), streams_(platform, {uart_.stream()}) {}

    static constexpr const char* name() { return "uart"; }

    core::Status init(core::InitStage stage) {
      if (stage == core::InitStage::stage1 && uart_.init() != hal::Status::ok) {
        return core::Status::initialization_failed;
      }
      return core::Status::ok;
    }

    void stop() { uart_.deinit(); }

    std::optional<console::InputLine> get_line() { return streams_.get_line(); }

    void replied() { streams_.replied(); }

    void output(const core::LogRecord& record) { streams_.output(record); }

    bool ready(const core::LogRecord& record, bool pressed) {
      return streams_.ready(record, pressed);
    }

    std::uint32_t take_dropped() { return streams_.take_dropped(); }

    void log_statistics(core::SchedulerInterface<Event>& scheduler) {
      streams_.log_statistics(scheduler);
    }

   private:
    UartStream uart_;
    console::StreamSet<Platform, 1> streams_;
  };
}  // namespace tasuki::platform::stm32
