#include "uart.hpp"

#include <algorithm>

namespace {
  // HAL callbacks have no user context. This route owns no application state.
  tasuki::platform::stm32::UartStream* active_uart = nullptr;
}  // namespace

namespace tasuki::platform::stm32 {
  bool UartStream::Driver::start(const std::uint8_t* bytes, std::size_t size) {
    return board::StartTransmit(bytes, size);
  }

  UartStream::UartStream(Platform& platform, io::stream::Delivery delivery)
      : delivery_(delivery), output_(platform, driver_, board::tx_storage) {}

  hal::Status UartStream::init() {
    if (active_uart || attempted_) {
      return hal::Status::initialization_failed;
    }
    attempted_ = true;
    if (HAL_UARTEx_EnableFifoMode(board::kConsoleUart) != HAL_OK) {
      return hal::Status::initialization_failed;
    }
    active_uart = this;
    active_ = true;
    StartReceive();
    return hal::Status::ok;
  }

  void UartStream::StartReceive() {
    if (HAL_UART_Receive_IT(board::kConsoleUart, &rx_byte_, 1) != HAL_OK) {
      Error_Handler();
    }
  }

  void UartStream::received() {
    if (board::kConsoleUart->ErrorCode & ~HAL_UART_ERROR_DMA) {
      line_errors_.fetch_add(1, std::memory_order_relaxed);
    } else if (rx_.push(static_cast<char>(rx_byte_))) {
      rx_bytes_.fetch_add(1, std::memory_order_relaxed);
    }
    StartReceive();
  }

  void UartStream::error() {
    if (board::kConsoleUart->ErrorCode & HAL_UART_ERROR_DMA) {
      output_.error();
    }
    if (board::kConsoleUart->ErrorCode & ~HAL_UART_ERROR_DMA) {
      line_errors_.fetch_add(1, std::memory_order_relaxed);
    }
    // Overrun ends reception; other line errors can leave it active.
    if (board::kConsoleUart->RxState == HAL_UART_STATE_READY) {
      StartReceive();
    }
  }

  void UartStream::deinit() {
    if (active_uart != this) {
      return;
    }
    HAL_NVIC_DisableIRQ(board::kConsoleUartIrq);
    HAL_NVIC_DisableIRQ(board::kDmaIrq);
    HAL_UART_AbortTransmit(board::kConsoleUart);
    HAL_UART_AbortReceive(board::kConsoleUart);
    active_uart = nullptr;
    active_ = false;
  }

  const io::stream::Stream::Operations UartStream::kOperations{
      [](void* owner, std::size_t) { return Self(owner).rx_.peek(); },
      [](void* owner, std::size_t, std::size_t size) {
        Self(owner).rx_.consume(size);
      },
      [](void* owner, std::size_t, std::span<const std::string_view> pieces,
         std::uint32_t connection) {
        auto& self = Self(owner);
        if (!self.active_ || connection > 1) {
          return false;
        }
        for (const auto piece : pieces) {
          self.output_.write(piece);
        }
        return self.output_.flush() == core::Status::ok;
      },
      [](void* owner, std::size_t) {
        return Self(owner).active_ ? Self(owner).output_.writable()
                                   : std::size_t{0};
      },
      [](void* owner, std::size_t) {
        return Self(owner).active_ ? std::uint32_t{1} : std::uint32_t{0};
      },
      [](void* owner, std::size_t) {
        auto& self = Self(owner);
        const auto tx = self.output_.counters();
        io::stream::Counters counters;
        counters.rx_bytes = self.rx_bytes_.load(std::memory_order_relaxed);
        counters.tx_bytes = tx.sent_bytes;
        counters.rx_dropped = self.rx_.dropped();
        counters.tx_dropped = tx.dropped_frames + tx.errors;
        counters.line_errors =
            self.line_errors_.load(std::memory_order_relaxed);
        return counters;
      },
      true,
      [](void* owner, std::size_t) { return Self(owner).rx_.size(); }};


}  // namespace tasuki::platform::stm32

extern "C" void HAL_UART_RxCpltCallback(UART_HandleTypeDef* uart) {
  if (uart == board::kConsoleUart && active_uart) {
    active_uart->received();
  }
}

extern "C" void HAL_UART_TxCpltCallback(UART_HandleTypeDef* uart) {
  if (uart == board::kConsoleUart && active_uart) {
    active_uart->complete();
  }
}

extern "C" void HAL_UART_ErrorCallback(UART_HandleTypeDef* uart) {
  if (uart == board::kConsoleUart && active_uart) {
    active_uart->error();
  }
}
