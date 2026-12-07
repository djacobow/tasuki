#pragma once


#include "core/schedule/module.hpp"
#include "file.h"
#include "protocol.h"

namespace tasuki::update {


  // Optional scheduler/command adapter. The engine and transport remain usable
  // without Tasuki. Transport polling is supplied after passive construction.
  template <typename Event = core::NoEvent, bool Files = false>
  class Module : public core::Module<Module<Event, Files>, Event> {
   public:
    explicit Module(Engine& engine, FileSource source = {},
                    const char* name = nullptr)
        : core::Module<Module<Event, Files>, Event>(name),
          engine_(engine),
          file_(engine, source) {}

    static constexpr const char* name() { return "ota"; }

    static constexpr auto tasks() {
      if constexpr (Files) {
        return std::array{
            TASUKI_PERIODIC(Module, Poll, std::chrono::milliseconds{1}),
            TASUKI_TASK(Module, FilePoll)};
      } else {
        return std::array{
            TASUKI_PERIODIC(Module, Poll, std::chrono::milliseconds{1})};
      }
    }

    static constexpr auto commands() {
      constexpr auto common = std::array{
          TASUKI_COMMAND(Module, Enable, "enable",
                         "Enable firmware uploads until reset"),
          TASUKI_COMMAND(Module, Disable, "disable",
                         "Disable uploads and abort incomplete installation"),
          TASUKI_COMMAND(Module, Report, "status",
                         "Report firmware update progress")};
      if constexpr (Files) {
        return std::array{
            common[0], common[1], common[2],
            TASUKI_COMMAND(
                Module, Prepare, "init",
                "Validate and reserve an SD package (mount read-only first)",
                core::arg("path")),
            TASUKI_COMMAND(
                Module, Install, "install",
                "Install the prepared SD package; reset explicitly afterward")};
      } else {
        return common;
      }
    }

    void transport(void* context, void (*poll)(void*)) {
      context_ = context;
      poll_ = poll;
    }

    void setup(void* context, core::Status (*initialize)(void*)) {
      setup_context_ = context;
      initialize_ = initialize;
    }

    core::Status init(core::InitStage stage) {
      return stage == core::InitStage::stage1 && initialize_
                 ? initialize_(setup_context_)
                 : core::Status::ok;
    }

   private:
    void Poll() {
      engine_.tick();
      if constexpr (Files) {
        if (engine_.active() && !file_.busy()) {
          network_since_file_ = true;
        }
      }
      if (poll_) {
        poll_(context_);
      }
    }

    core::Status Enable() {
      engine_.enable(true);
      I_("OTA enabled");
      return core::Status::ok;
    }

    core::Status Disable() {
      if constexpr (Files) {
        if (file_.busy()) {
          const auto result = ScheduleFile();
          if (result != core::Status::ok) {
            return result;
          }
          file_.cancel();
        }
      }
      engine_.enable(false);
      I_("OTA disabled");
      return core::Status::ok;
    }

    core::Status Report() {
      if constexpr (Files) {
        if (file_.busy() || (!network_since_file_ && !engine_.active() &&
                             file_.state() != FileUpdate::State::idle)) {
          FileReport();
          return core::Status::ok;
        }
      }
      I_("OTA {}: {}; received {}/{}; source TCP", state_name(engine_.state()),
         enum_name(engine_.status()), engine_.next_offset(), engine_.total());
      return core::Status::ok;
    }

    core::Status ScheduleFile() {
      return this->template schedule<&Module::FilePoll>(
          std::chrono::microseconds{0});
    }

    core::Status Prepare(std::string_view path) {
      auto result = ScheduleFile();
      if (result != core::Status::ok) {
        return result;
      }
      result = file_.prepare(path);
      if (result == core::Status::not_running ||
          result == core::Status::rejected) {
        E_("SD update requires a read-only mount; unmount a read-write volume "
           "first");
      }
      if (result == core::Status::ok) {
        network_since_file_ = false;
        file_request_.arm(this->scheduler().reply_to());
        I_("OTA SD validating: {}", file_.path());
      }
      return result;
    }

    core::Status Install() {
      auto result = ScheduleFile();
      if (result == core::Status::ok) {
        result = file_.install();
      }
      if (result == core::Status::ok) {
        file_request_.arm(this->scheduler().reply_to());
      }
      return result;
    }

    void FileReport() {
      I_("OTA SD {}: {}; {}/{}; {}", file_.phase(), enum_name(file_.status()),
         file_.progress(), file_.total(), file_.path());
    }

    // The SD worker reports to whoever prepared or installed it: progress
    // best effort, and a step runs only once its stream has room for the
    // two lines it may log, so a phase's result is not lost to a full
    // output; after core::ReplyRequest::kWait without room it carries on
    // and writes best effort, so an unread console cannot hold the update.
    void FilePoll() {
      if constexpr (Files) {
        if (!file_.busy()) {
          return;
        }
        if (!file_request_.ready(this->scheduler().now(), 2)) {
          (void)this->template schedule<&Module::FilePoll>(
              std::chrono::milliseconds{1});
          return;
        }
        auto in = this->scheduler().enter(file_request_.reply());
        const auto previous = file_.state();
        file_.tick();
        if (file_.state() != previous &&
            file_.state() == FileUpdate::State::prepared) {
          const auto& h = file_.header();
          I_("OTA SD prepared: version {}.{}.{}"
             " product {} layout {} image {}"
             " package {} slot {}",
             h.version.major, h.version.minor, h.version.build, h.product,
             h.revision, h.image_size, h.package_size,
             static_cast<char>('A' + static_cast<int>(file_.destination())));
        }
        // Bounded progress output, including verification/commit phases.
        if (!file_.busy() || ++report_ticks_ >= kReportTicks) {
          report_ticks_ = 0;
          FileReport();
        }
        if (file_.busy() && file_.state() != FileUpdate::State::prepared) {
          const auto result = this->template schedule<&Module::FilePoll>(
              std::chrono::milliseconds{1});
          if (result != core::Status::ok) {
            file_.cancel();
            E_("OTA SD worker: {}", enum_name(result));
          }
        }
      }
    }

    struct NoFile {
      NoFile(Engine&, FileSource) {}
    };

    static constexpr std::uint32_t kReportTicks = 1000;
    Engine& engine_;
    [[no_unique_address]] std::conditional_t<Files, FileUpdate, NoFile> file_;
    std::uint32_t report_ticks_ = 0;
    bool network_since_file_ = false;
    core::ReplyRequest file_request_;  // who prepared or installed the file
    void* context_ = nullptr;
    void (*poll_)(void*) = nullptr;
    void* setup_context_ = nullptr;
    core::Status (*initialize_)(void*) = nullptr;
  };


}  // namespace tasuki::update
