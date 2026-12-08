#pragma once

#include "core/schedule/module.hpp"
#include "scan.hpp"
#include "watchdog/watchdog.hpp"

namespace tasuki::machine_check {
  struct ModuleSnapshot : Snapshot {
    std::uintptr_t ram_address, flash_address;
  };

  template <typename Backend, typename Event = core::NoEvent>
  class Module final : public core::Module<Module<Backend, Event>, Event> {
   public:
    static constexpr const char* name() { return "machine"; }

    static constexpr auto tasks() {
      return std::array{TASUKI_BACKGROUND_PERIODIC(
          Module, Check, std::chrono::milliseconds{10})};
    }

    static constexpr auto commands() {
      return std::array{TASUKI_COMMAND(Module, Report, "status",
                                       "Machine checks and sweep progress")};
    }

    const Scan<Backend>& scan() const { return scan_; }

    ModuleSnapshot snapshot() const {
      const auto status = scan_.snapshot();
      return {status, backend_.ram_address(status.ram.offset),
              backend_.flash_address(status.flash.offset)};
    }

    watchdog::Check health_check() {
      return {"machine_check", this, [](void* p) {
                const auto& scan = static_cast<Module*>(p)->scan();
                return watchdog::Failure{scan.failure, "machine_check", name(),
                                         PhaseName(scan.failed_check)};
              }};
    }

   private:
    static const char* PhaseName(Phase phase) {
      constexpr std::array names{"registers", "RAM", "flash", "failed"};
      return names[static_cast<unsigned>(phase)];
    }

    void Check() {
      if (scan_.state() != Phase::failed) {
        scan_.tick(backend_);
        if (scan_.state() == Phase::failed) {
          // The error first: a busy logger keeps the record that names the
          // failure before the progress rows (CORE-023-03).
          const auto status = snapshot();
          Failure(status);
          Progress(status);
        }
      }
    }

    // `status`: a report listed a line at a time
    // (SchedulerInterface::list()), and the failure, if any.
    core::Status Report() {
      const auto status =
          this->scheduler().template list<&Module::StatusReport>(*this);
      return status != core::Status::ok ? status : snapshot().failure;
    }

    // The same five rows whatever the result, which comes last: a listing
    // retried after a stall (CORE-014-07) skips rows by position and reads
    // a fresh snapshot each step, so a failure that happens mid-listing
    // still shows, in the last row.
    void StatusReport() {
      const auto status = snapshot();
      Progress(status);
      if (status.failure != core::Status::ok) {
        Failure(status);
      } else {
        I_("Machine check passing");
      }
    }

    void Failure([[maybe_unused]] const ModuleSnapshot& status) {
      E_("Machine check failed: {} ({})", PhaseName(status.failed_check),
         enum_name(status.failure));
    }

    void Progress([[maybe_unused]] const ModuleSnapshot& status) {
      I_("Phase {}, slices {}", PhaseName(status.phase), status.slices);
      I_("Register passes {}", status.register_passes);
      I_("RAM 0x{08x}, chunks {}, sweeps {}", status.ram_address,
         status.ram.chunks, status.ram.sweeps);
      I_("Flash 0x{08x}, chunks {}, sweeps {}", status.flash_address,
         status.flash.chunks, status.flash.sweeps);
    }

    Backend backend_;
    Scan<Backend> scan_;
  };
}  // namespace tasuki::machine_check
