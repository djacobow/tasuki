#include "usb.hpp"

#include "usb_device.h"

namespace {
  // The STM32 C middleware offers no user-context parameter for these
  // callbacks. This pointer routes them to an application-owned provider; it
  // owns no state.
  tasuki::platform::stm32::UsbStream* active_usb = nullptr;
}  // namespace

namespace tasuki::platform::stm32 {


  UsbStream::UsbStream(Platform& platform, io::stream::Delivery delivery)
      : platform_(platform),
        delivery_(delivery),
        output_(platform, driver_, storage_) {}

  bool UsbStream::Driver::start(const std::uint8_t* bytes, std::size_t size) {
    return UsbDeviceTransmit(bytes, static_cast<std::uint32_t>(size));
  }

  hal::Status UsbStream::init() {
    if (active_usb || attempted_) {
      return hal::Status::initialization_failed;
    }
    attempted_ = true;
    active_usb = this;
    if (UsbDeviceInit()) {
      active_ = true;
      return hal::Status::ok;
    }
    deinit();
    return hal::Status::initialization_failed;
  }

  void UsbStream::deinit() {
    if (active_usb != this) {
      return;
    }
    UsbDeviceStop();
    active_usb = nullptr;
    active_ = false;
  }

  bool UsbStream::receive(const std::uint8_t* bytes, std::uint32_t size) {
    for (std::uint32_t i = 0; i < size; ++i) {
      if (rx_.push(static_cast<char>(bytes[i]))) {
        rx_bytes_.fetch_add(1, std::memory_order_relaxed);
      }
    }
    return rx_.space() >= kPacketSize;
  }

  // Task side, after taking bytes out of the ring: let the host send again
  // once a full packet fits (a no-op unless reception is paused).
  void UsbStream::Resume() {
    if (rx_.space() >= kPacketSize) {
      UsbDeviceResumeReceive();
    }
  }

  // USB interrupt: drop output queued for the old connection at once (as the
  // transfer it belonged to is gone); the task clears input at its next look.
  void UsbStream::reset() {
    output_.discard();
    reset_.store(true, std::memory_order_release);
  }

  // A new connection number when the device becomes ready (the host opened
  // the port) or the host reset it. Only a reset discards input: bytes the
  // host sent right after opening belong to the new connection.
  std::uint32_t UsbStream::Connection() {
    const bool ready = active_ && UsbDeviceReady();
    const bool reset = reset_.exchange(false, std::memory_order_acq_rel);
    if (reset) {
      rx_.clear();  // output was discarded in the interrupt
      Resume();
    }
    if (!ready) {
      connection_ = 0;
      return 0;
    }
    if (connection_ == 0 || reset) {
      connection_ = ++counter_ == 0 ? ++counter_ : counter_;
    }
    return connection_;
  }

  const io::stream::Stream::Operations UsbStream::kOperations{
      [](void* owner, std::size_t) { return Self(owner).rx_.peek(); },
      [](void* owner, std::size_t, std::size_t size) {
        Self(owner).rx_.consume(size);
        Self(owner).Resume();
      },
      [](void* owner, std::size_t, std::span<const std::string_view> pieces,
         std::uint32_t connection) {
        auto& self = Self(owner);
        const auto current = self.Connection();
        if (current == 0 || (connection && connection != current)) {
          return false;
        }
        for (const auto piece : pieces) {
          self.output_.write(piece);
        }
        // A reset since Connection() looked (its interrupt sets reset_ and
        // discards output) means the frame belongs to an old connection:
        // checked under the same guard that commits it.
        return self.output_.flush([&self] {
          return !self.reset_.load(std::memory_order_acquire);
        }) == core::Status::ok;
      },
      [](void* owner, std::size_t) {
        return Self(owner).Connection() ? Self(owner).output_.writable()
                                        : std::size_t{0};
      },
      [](void* owner, std::size_t) { return Self(owner).Connection(); },
      [](void* owner, std::size_t) {
        auto& self = Self(owner);
        const auto tx = self.output_.counters();
        io::stream::Counters counters;
        counters.rx_bytes = self.rx_bytes_.load(std::memory_order_relaxed);
        counters.tx_bytes = tx.sent_bytes;
        counters.rx_dropped = self.rx_.dropped();
        counters.tx_dropped = tx.dropped_frames + tx.errors;
        return counters;
      },
      true,
      [](void* owner, std::size_t) { return Self(owner).rx_.size(); }};


}  // namespace tasuki::platform::stm32

extern "C" bool UsbReceive(const std::uint8_t* bytes, std::uint32_t size) {
  return active_usb ? active_usb->receive(bytes, size) : true;
}

extern "C" void UsbTransmitComplete() {
  if (active_usb) {
    active_usb->complete();
  }
}

extern "C" void UsbSessionReset() {
  if (active_usb) {
    active_usb->reset();
  }
}
