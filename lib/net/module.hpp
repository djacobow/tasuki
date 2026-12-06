#pragma once


#include "core/schedule/module.hpp"
#include "service.h"

namespace tasuki::net {


  // Optional Tasuki adapter. The service, its clock, and driver remain
  // application owned. Hardware faults never fail initialization of unrelated
  // modules.
  template <typename Event>
  class Module final : public core::Module<Module<Event>, Event> {
   public:
    // Optional configuration factory runs in stage1, after platform setup.
    explicit Module(Service& service, Config (*configure)() = nullptr,
                    const char* name = nullptr)
        : core::Module<Module<Event>, Event>(name),
          service_(service),
          configure_(configure) {}

    static constexpr const char* name() { return "net"; }

    static constexpr auto tasks() {
      return std::array{core::TaskDescriptor<Module>{"poll", &Module::Poll}};
    }

    static constexpr auto commands() {
      return std::array{TASUKI_COMMAND(Module, Status, "status",
                                       "Ethernet link, IPv4, and counters")};
    }

    core::Status init(core::InitStage stage) {
      if (stage != core::InitStage::stage1) {
        return core::Status::ok;
      }
      if (!(configure_ ? service_.init(configure_()) : service_.init())) {
        E_("Ethernet initialization failed; reset to retry");
        return core::Status::ok;
      }
      return this->scheduler().template schedule<&Module::Poll>(
          *this, std::chrono::milliseconds{1}, core::Mode::repeat);
    }

   private:
    void Poll() {
      service_.poll();
      const auto current = service_.snapshot();
      if (current.state != previous_.state || current.link != previous_.link ||
          current.address != previous_.address) {
        Report(current);
      }
      previous_ = current;
    }

    // A report listed a line at a time (SchedulerInterface::list()).
    core::Status Status() {
      return this->scheduler().template list<&Module::StatusReport>(*this);
    }

    void StatusReport() { Report(service_.snapshot()); }

    void Report([[maybe_unused]] const Snapshot& s) {
      I_("{}, link {}, IP {}.{}.{}.{}", state_name(s.state), link_name(s.link),
         std::uint32_t(s.address[0]), std::uint32_t(s.address[1]),
         std::uint32_t(s.address[2]), std::uint32_t(s.address[3]));
      I_("Mask {}.{}.{}.{} gateway {}"
         ".{}.{}.{}",
         std::uint32_t(s.netmask[0]), std::uint32_t(s.netmask[1]),
         std::uint32_t(s.netmask[2]), std::uint32_t(s.netmask[3]),
         std::uint32_t(s.gateway[0]), std::uint32_t(s.gateway[1]),
         std::uint32_t(s.gateway[2]), std::uint32_t(s.gateway[3]));
      I_("MAC {02x}:{02x}:{02x}:{02x}"
         ":{02x}:{02x}",
         std::uint32_t(s.mac[0]), std::uint32_t(s.mac[1]),
         std::uint32_t(s.mac[2]), std::uint32_t(s.mac[3]),
         std::uint32_t(s.mac[4]), std::uint32_t(s.mac[5]));
      I_("RX {} TX {} dropped RX/TX {}/{}"
         " errors {}",
         s.rx, s.tx, s.dropped_rx, s.dropped_tx, s.errors);
    }

    Service& service_;
    Config (*configure_)();
    Snapshot previous_{};
  };


}  // namespace tasuki::net
