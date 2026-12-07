#pragma once

#include <algorithm>
#include <cinttypes>
#include <optional>

#include "core/schedule/module.hpp"
#include "core/state_machine/state_machine.hpp"
#include "read_file.h"
#include "transfer.h"
#include "volume.h"

namespace tasuki::storage {


#define TASUKI_MOUNT_MODES(X) X(ro) X(rw)
  TASUKI_ENUM(MountMode, std::uint8_t, TASUKI_MOUNT_MODES)
#undef TASUKI_MOUNT_MODES

  // FatFs commands over a borrowed BlockDevice. Name each instance when
  // mounting more than one volume; its commands then route by that name (e.g.
  // "sd ls", "flash ls").
  //
  // Admission: one request at a time; another returns busy. Commands return
  //   acceptance only; completion and errors are logged later.
  // Ownership: handlers copy their path and text arguments before returning.
  // Execution: handlers only schedule a one-shot worker task. FatFs calls,
  //   which may yield while media I/O is pending, run in that worker, never in
  //   a command handler. It returns between entries and preview chunks so logs
  //   and events drain; being non-periodic, a slow card is not a missed
  //   heartbeat.
  // Deadline: bounded by the block device's own transfer timeouts.
  // Failure: FatFs and device failures end the request with a logged status.
  //   The volume stays mounted, but after a media failure it is unusable
  //   until unmounted, the media reinitialized and mounted again. Nothing is
  //   retried.
  // Lifetime: the block device outlives the module; unmount before replacing
  //   media.
  template <typename Event = core::NoEvent>
  class Module : public core::Module<Module<Event>, Event> {
    static constexpr auto kContinueDelay = std::chrono::milliseconds{1};
    static constexpr std::uint32_t kDefaultRead = 128;
    static constexpr std::uint32_t kMaximumRead = 4096;
    static constexpr std::uint32_t kMaximumEntries = 256;

   public:
    explicit Module(const BlockDevice& device, const char* name = nullptr)
        : core::Module<Module<Event>, Event>(name), volume_(device) {}

    static constexpr const char* name() { return "fs"; }

    static constexpr auto tasks() {
      return std::array{TASUKI_TASK(Module, Poll)};
    }

    static constexpr auto commands() {
      return std::array{
          TASUKI_COMMAND(Module, Mount, "mount",
                         "Mount media (default ro); the media must be ready",
                         core::arg("mode")),
          TASUKI_COMMAND(
              Module, Create, "create",
              "Create a new text file, sync and close (rw mount required)",
              core::arg("path"), core::arg("text")),
          TASUKI_COMMAND(Module, Remove, "rm",
                         "Remove a file (rw mount required; no directories)",
                         core::arg("path")),
          TASUKI_COMMAND(Module, Unmount, "unmount",
                         "Unmount and release media"),
          TASUKI_COMMAND(Module, List, "ls",
                         "List directory (up to 256 entries)",
                         core::arg("path")),
          TASUKI_COMMAND(Module, Read, "read",
                         "Hex/ASCII file preview (default 128 bytes)",
                         core::arg("path"), core::arg("offset"),
                         core::arg("count").range(1u, kMaximumRead))};
    }

    core::Status init(core::InitStage stage) {
      return stage == core::InitStage::stage1 && volume_.attach() != FR_OK
                 ? core::Status::initialization_failed
                 : core::Status::ok;
    }

    core::Status Mount(std::optional<MountMode> mode = std::nullopt) {
      if (busy_) {
        return core::Status::busy;
      }
      write_access_ = mode.value_or(MountMode::ro) == MountMode::rw;
      return Submit(Operation::mount, {});
    }

    core::Status Create(std::string_view path, std::string_view text) {
      if (busy_) {
        return core::Status::busy;
      }
      if (text.size() > text_.size()) {
        return core::Status::invalid_argument;
      }
      std::copy(text.begin(), text.end(), text_.begin());
      text_size_ = text.size();
      return Submit(Operation::create, path);
    }

    core::Status Remove(std::string_view path) {
      return Submit(Operation::remove, path);
    }

    core::Status Unmount() { return Submit(Operation::unmount, {}); }

    core::Status List(std::optional<std::string_view> path) {
      return Submit(Operation::list, path.value_or("/"));
    }

    core::Status Read(std::string_view path,
                      std::optional<std::uint32_t> offset,
                      std::optional<std::uint32_t> count) {
      if (busy_) {
        return core::Status::busy;
      }
      if (count && (*count == 0 || *count > kMaximumRead)) {
        return core::Status::invalid_argument;
      }
      offset_ = offset.value_or(0);
      remaining_ = count.value_or(kDefaultRead);
      return Submit(Operation::read, path);
    }

    // Address-only wiring; reservation happens later and excludes queued and
    // executing filesystem commands, even across cooperative yields.
    ReadFile read_file() {
      return {
          this,
          [](void* p) {
            auto& m = *static_cast<Module*>(p);
            if (m.busy_) {
              return core::Status::busy;
            }
            if (!m.volume_.mounted()) {
              return core::Status::not_running;
            }
            if (!m.volume_.read_only()) {
              return core::Status::rejected;
            }
            m.busy_ = true;
            return core::Status::ok;
          },
          [](void* p) { static_cast<Module*>(p)->busy_ = false; },
          [](void* p, std::string_view path) {
            return FileStatus(static_cast<Module*>(p)->volume_.open(path));
          },
          [](void* p, std::span<std::byte> bytes, std::uint32_t& count) {
            return FileStatus(static_cast<Module*>(p)->volume_.read(
                {reinterpret_cast<std::uint8_t*>(bytes.data()), bytes.size()},
                count));
          },
          [](void* p, std::uint32_t offset) {
            return FileStatus(static_cast<Module*>(p)->volume_.seek(offset));
          },
          [](void* p) {
            return FileStatus(static_cast<Module*>(p)->volume_.close());
          }};
    }

    // Generic transfer access: downloads permit ro/rw; uploads require rw.
    // Constructing this descriptor does not touch the module or hardware.
    FileAccess file_access() {
      return {&volume_, this,
              [](void* p, bool write) {
                auto& m = *static_cast<Module*>(p);
                if (m.busy_) {
                  return FR_LOCKED;
                }
                if (!m.volume_.mounted()) {
                  return FR_NOT_READY;
                }
                if (write && m.volume_.read_only()) {
                  return FR_WRITE_PROTECTED;
                }
                m.busy_ = true;
                return FR_OK;
              },
              [](void* p) { static_cast<Module*>(p)->busy_ = false; }};
    }

   private:
    static core::Status FileStatus(FRESULT result) {
      switch (result) {
        case FR_OK:
          return core::Status::ok;
        case FR_LOCKED:
          return core::Status::busy;
        case FR_NOT_READY:
          return core::Status::not_running;
        case FR_NO_FILE:
        case FR_NO_PATH:
          return core::Status::not_found;
        case FR_INVALID_NAME:
        case FR_INVALID_PARAMETER:
          return core::Status::invalid_argument;
        case FR_TIMEOUT:
          return core::Status::timeout;
        default:
          return core::Status::io_error;
      }
    }
    enum class Operation { mount, unmount, list, read, create, remove };
    enum class State {
      idle,
      mount,
      unmount,
      open_directory,
      list,
      open_file,
      read,
      remove,
      create,
      write,
      sync,
      close,
      done,
      failed,
      count
    };

    struct Machine
        : core::StateMachine<Machine, State, State::idle,
                             static_cast<std::size_t>(State::count)> {
      void Step(State cs, State& ns, Module& m) {
        switch (cs) {
          case State::idle:
          case State::done:
          case State::failed:
            if (m.requested_) {
              m.requested_ = false;
              m.entries_ = 0;
              switch (m.operation_) {
                case Operation::mount:
                  ns = State::mount;
                  break;
                case Operation::unmount:
                  ns = State::unmount;
                  break;
                case Operation::list:
                  ns = State::open_directory;
                  break;
                case Operation::remove:
                  ns = State::remove;
                  break;
                case Operation::create:
                  ns = State::create;
                  break;
                case Operation::read:
                  ns = State::open_file;
                  break;
              }
            }
            break;
          case State::mount:
            m.result_ = m.volume_.mount(m.write_access_);
            ns = m.result_ == FR_OK ? State::done : State::failed;
            break;
          case State::unmount:
            m.result_ = m.volume_.unmount();
            ns = m.result_ == FR_OK ? State::done : State::failed;
            break;
          case State::open_directory:
            m.result_ = m.volume_.open_directory(m.path_.data());
            ns = m.result_ == FR_OK ? State::list : State::failed;
            break;
          case State::list: {
            FILINFO entry{};
            m.result_ = m.volume_.next(entry);
            if (m.result_ != FR_OK) {
              ns = State::failed;
            } else if (!entry.fname[0]) {
              ns = State::close;
            } else {
              m.Entry(entry);
              if (++m.entries_ == kMaximumEntries) {
                m.Limit();
                ns = State::close;
              }
            }
            break;
          }
          case State::open_file:
            m.result_ = m.volume_.open(m.path_.data(), m.offset_);
            ns = m.result_ == FR_OK ? State::read : State::failed;
            break;
          case State::read: {
            std::array<std::uint8_t, 16> bytes{};
            std::uint32_t count = 0;
            m.result_ =
                m.volume_.read(std::span{bytes}.first(std::min<std::size_t>(
                                   bytes.size(), m.remaining_)),
                               count);
            if (m.result_ != FR_OK) {
              ns = State::failed;
            } else {
              if (count) {
                m.Bytes(std::span{bytes}.first(count));
              }
              m.offset_ += count;
              m.remaining_ -= count;
              if (!count || !m.remaining_) {
                ns = State::close;
              }
            }
            break;
          }
          case State::remove:
            m.result_ = m.volume_.remove(m.path_.data());
            ns = m.result_ == FR_OK ? State::done : State::failed;
            break;
          case State::create:
            m.result_ = m.volume_.create(m.path_.data());
            ns = m.result_ == FR_OK ? State::write : State::failed;
            break;
          case State::write: {
            std::uint32_t count = 0;
            m.result_ =
                m.volume_.write(std::span{m.text_}.first(m.text_size_), count);
            if (m.result_ == FR_OK && count != m.text_size_) {
              m.result_ = FR_DENIED;
            }
            ns = m.result_ == FR_OK ? State::sync : State::failed;
            break;
          }
          case State::sync:
            m.result_ = m.volume_.sync();
            ns = m.result_ == FR_OK ? State::close : State::failed;
            break;
          case State::close:
            m.result_ = m.volume_.close();
            ns = m.result_ == FR_OK ? State::done : State::failed;
            break;
          case State::count:
            break;
        }
      }

      void OnEnter(State state, Module& m) {
        if (state == State::done || state == State::failed) {
          if (state == State::failed) {
            (void)m.volume_.close();
          }
          m.Finish();
          m.busy_ = false;
        }
      }
    };

    core::Status Submit(Operation operation, std::string_view path) {
      if (busy_) {
        return core::Status::busy;
      }
      if (path.size() > Volume::kPathCapacity || path.find('\0') != path.npos ||
          path.find(':') != path.npos) {
        return core::Status::invalid_argument;
      }
      std::copy(path.begin(), path.end(), path_.begin());
      path_[path.size()] = '\0';
      operation_ = operation;
      requested_ = busy_ = true;
      request_.arm(this->scheduler().reply_to());
      const auto status =
          this->template schedule<&Module::Poll>(std::chrono::microseconds{0});
      if (status != core::Status::ok) {
        requested_ = busy_ = false;
      }
      return status;
    }

    // A step logs at most two lines (an entry and the listing limit, or the
    // result), to the requester's session: it waits until they fit, so a
    // listing or a result is not lost to a full output; after
    // core::ReplyRequest::kWait without room it carries on best effort, so
    // an unread console cannot keep the volume reserved.
    void Poll() {
      if (request_.ready(this->scheduler().now(), 2)) {
        auto in = this->scheduler().enter(request_.reply());
        (void)machine_.tick(*this);
      }
      if (!busy_) {
        request_.done();
      } else if (this->template schedule<&Module::Poll>(kContinueDelay) !=
                 core::Status::ok) {
        (void)volume_.close();
        requested_ = busy_ = false;
        request_.done();
      }
    }

    void Entry(FILINFO& entry) {
      for (char& c : entry.fname) {
        if (!c) {
          break;
        }
        if (static_cast<unsigned char>(c) < 32 || c == 127) {
          c = '?';
        }
      }
      I_("{} {} {}", entry.fattrib & AM_DIR ? 'd' : 'f',
         static_cast<std::uint32_t>(entry.fsize), entry.fname);
    }

    void Bytes(std::span<const std::uint8_t> bytes) {
      constexpr char digits[] = "0123456789abcdef";
      std::array<char, 33> hex{};
      std::array<char, 17> ascii{};
      for (std::size_t i = 0; i < bytes.size(); ++i) {
        hex[2 * i] = digits[bytes[i] >> 4];
        hex[2 * i + 1] = digits[bytes[i] & 15];
        ascii[i] = bytes[i] >= 32 && bytes[i] <= 126
                       ? static_cast<char>(bytes[i])
                       : '.';
      }
      I_("{08x}  {}  {}", offset_, hex.data(), ascii.data());
    }

    void Limit() {
      W_("Directory listing limited to {} entries", kMaximumEntries);
    }

    void Finish() {
      if (result_ != FR_OK) {
        E_("Filesystem: {}", result_name(result_));
      } else if (operation_ == Operation::mount) {
        I_("Filesystem mounted {}", write_access_ ? "read-write" : "read-only");
      } else if (operation_ == Operation::unmount) {
        I_("Filesystem unmounted");
      } else {
        I_("Filesystem request complete");
      }
    }

    core::ReplyRequest request_;  // who asked for the current operation
    std::array<std::uint8_t, 128> text_{};
    std::size_t text_size_ = 0;
    bool write_access_ = false;
    Volume volume_;
    Machine machine_;
    std::array<char, Volume::kPathCapacity + 1> path_{};
    Operation operation_ = Operation::mount;
    FRESULT result_ = FR_OK;
    std::uint32_t offset_ = 0, remaining_ = 0, entries_ = 0;
    bool busy_ = false, requested_ = false;
  };


}  // namespace tasuki::storage
