#pragma once

#include <array>
#include <limits>

#include "core/schedule/module.hpp"
#include "source.hpp"

namespace tasuki::core {


  // Fixed-storage complete-line dispatcher. Modules and scheduler must outlive
  // it. Call only on the scheduler thread after initialization, from a
  // callback. Input collection/serialization belongs to the application, never
  // this class. LineCapacity counts input bytes (no terminator);
  // ArgumentCapacity includes prefix and command. Help/errors use ordinary
  // best-effort buffered logging.
  template <typename Event, typename... Modules, std::size_t LineCapacity,
            std::size_t ArgumentCapacity>
  class CommandDispatcher<Event, ModuleList<Modules...>, LineCapacity,
                          ArgumentCapacity> {
    static_assert(LineCapacity > 0 && ArgumentCapacity >= 2);
    static_assert(LineCapacity <= std::numeric_limits<int>::max());

    template <typename M>
      requires ModuleFor<M, Event>
    static consteval bool ValidModule() {
      constexpr auto commands = M::commands();
      if (commands.empty()) {
        return true;
      }
      // A fixed type-level route is checked here; instance routes are checked
      // when sources are bound.
      if (M::command_prefix() && (!ValidCommandName(M::command_prefix()) ||
                                  EqualName(M::command_prefix(), "help"))) {
        return false;
      }
      for (std::size_t i = 0; i < commands.size(); ++i) {
        const auto& c = commands[i];
        if (!ValidCommandName(c.name) || EqualName(c.name, "help") ||
            !c.callback || !c.help || !*c.help || !c.handler || !*c.handler) {
          return false;
        }
        for (std::size_t j = 0; j < i; ++j) {
          if (EqualName(c.name, commands[j].name)) {
            return false;
          }
        }
      }
      return true;
    }

    static_assert((ValidModule<Modules>() && ...), "invalid command metadata");

    struct Entry {
      void* module;
      const char* (*route)(const void*);
      Status (*dispatch)(CommandDispatcher&, void*, CommandArguments, bool&);
      void (*help)(CommandDispatcher&, const void*);
    };

   public:
    // Stores module addresses only; routes are read from the instances once
    // they have been constructed (see validate()).
    CommandDispatcher(ModuleList<Modules...> modules,
                      SchedulerInterface<Event>& scheduler)
        : scheduler_(scheduler) {
      std::apply([&](auto*... module) { (Register(module), ...); },
                 modules.items);
    }

    // Check instance command routes: valid names, not "help", and unique
    // (case-insensitive). Call after every module has been constructed.
    [[nodiscard]] Status validate() const {
      if (!valid_) {
        return Status::invalid_argument;
      }
      for (std::size_t i = 0; i < count_; ++i) {
        const char* route = Route(i);
        if (!ValidCommandName(route) || EqualName(route, "help")) {
          return Status::invalid_argument;
        }
        for (std::size_t j = 0; j < i; ++j) {
          if (EqualName(route, Route(j))) {
            return Status::duplicate_name;
          }
        }
      }
      return Status::ok;
    }

    // Bind sources during application initialization (normally stage2), after
    // all endpoints have been constructed. No polling or allocation is added.
    // Invalid or duplicate routes leave every source unbound.
    template <std::size_t Sources>
    Status bind_sources(CommandSourceList<Sources> sources) {
      const auto status = validate();
      if (status != Status::ok) {
        return status;
      }
      for (auto* source : sources.items) {
        source->Bind(*this);
      }
      return Status::ok;
    }

    CommandDispatcher(const CommandDispatcher&) = delete;
    CommandDispatcher& operator=(const CommandDispatcher&) = delete;

    // Reject a malformed/oversized line before invoking any handler. Borrowed
    // argument views survive until return. Reentry returns busy without
    // touching active storage. No concurrent dispatch or interrupt dispatch is
    // supported.
    Status dispatch(std::string_view line) {
      struct Request {
        CommandDispatcher* self;
        std::string_view line;
      };

      Request request{this, line};
      return scheduler_.Invoke(
          {"core", "command"},
          [](void* argument) {
            auto& r = *static_cast<Request*>(argument);
            bool diagnosed = false;
            Status status = r.self->Dispatch(r.line, diagnosed);
            if (status != Status::ok && !diagnosed) {
              r.self->Error(status);
            }
            return status;
          },
          &request);
    }

   private:
    static constexpr bool Space(char c) {
      return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' ||
             c == '\f';
    }

    template <typename M>
    void Register(M* module) {
      if (!module) {
        valid_ = false;
      }
      if constexpr (!M::commands().empty()) {
        entries_[count_++] = {
            module,
            [](const void* object) {
              return static_cast<const M*>(object)->command_route();
            },
            [](CommandDispatcher& self, void* object, CommandArguments args,
               bool& diagnosed) {
              return self.Handle(*static_cast<M*>(object), args, diagnosed);
            },
            [](CommandDispatcher& self, const void* object) {
              self.Help(*static_cast<const M*>(object));
            }};
      }
    }

    const char* Route(std::size_t index) const {
      return entries_[index].route(entries_[index].module);
    }

    Status Parse(std::string_view line) {
      if (line.size() > LineCapacity) {
        return Status::line_too_long;
      }
      for (char c : line) {
        if (!c) {
          return Status::parse_error;
        }
      }
      argc_ = 0;
      std::size_t read = 0, write = 0;
      while (read < line.size()) {
        if (Space(line[read])) {
          ++read;
          continue;
        }
        if (argc_ == ArgumentCapacity) {
          return Status::too_many_arguments;
        }
        const std::size_t start = write;
        bool quoted = line[read] == '"';
        if (quoted) {
          ++read;
        }
        bool closed = !quoted;
        while (read < line.size()) {
          char c = line[read];
          if (c == '\\' && read + 1 < line.size() &&
              (line[read + 1] == '"' || line[read + 1] == '\\')) {
            buffer_[write++] = line[read + 1];
            read += 2;
            continue;
          }
          if (c == '"') {
            if (!quoted) {
              return Status::parse_error;
            }
            ++read;
            closed = true;
            if (read < line.size() && !Space(line[read])) {
              return Status::parse_error;
            }
            break;
          }
          if (!quoted && Space(c)) {
            break;
          }
          buffer_[write++] = c;
          ++read;
        }
        if (!closed) {
          return Status::parse_error;
        }
        arguments_[argc_++] =
            std::string_view(buffer_.data() + start, write - start);
      }
      return Status::ok;
    }

    Status Dispatch(std::string_view line, bool& diagnosed) {
      if (busy_) {
        return Status::busy;
      }
      if (!valid_) {
        return Status::invalid_argument;
      }

      struct Active {
        bool& flag;

        explicit Active(bool& flag) : flag(flag) { flag = true; }

        ~Active() { flag = false; }
      } active(busy_);

      Status status = Parse(line);
      if (status != Status::ok || !argc_) {
        return status;
      }
      auto match = lazy_match(arguments_[0], count_ + 1, [&](std::size_t i) {
        return std::string_view(i == count_ ? "help" : Route(i));
      });
      if (match.status != Status::ok) {
        return match.status;
      }
      if (match.index == count_) {
        if (argc_ != 1) {
          return Status::invalid_argument;
        }
        return scheduler_.template list<&CommandDispatcher::HelpReport>(
            *this, static_cast<std::uint32_t>(count_));
      }
      auto& entry = entries_[match.index];
      return entry.dispatch(*this, entry.module,
                            CommandArguments(arguments_.data() + 1, argc_ - 1),
                            diagnosed);
    }

    // Help listings are a report run as a job (SchedulerInterface::list()),
    // so a long listing goes out a line at a time as its output has room,
    // and each session has its own. argument is the help entry to list, or
    // count_ for every entry after the "help" line.
    void HelpReport(std::uint32_t argument) {
      std::size_t first = argument, end = argument + 1;
      if (argument >= count_) {
        TASUKI_LOG(scheduler_, Level::info, "help - list all commands");
        first = 0;
        end = count_;
      }
      for (auto index = first; index < end; ++index) {
        entries_[index].help(*this, entries_[index].module);
      }
    }

    // Log the module's help lines.
    template <typename M>
    void Help([[maybe_unused]] const M& module) {
#if TASUKI_LOGGING
      scheduler_.log(Level::info, "{}:", module.command_route());
      scheduler_.log(Level::info, "  help - list module commands");
      static constexpr const auto& commands =
          detail::CommandTable<M>::descriptors;
      for (const auto& command : commands) {
        scheduler_.log(Level::info, "  {} - {}", command.name, command.help);
        for (std::size_t i = 0; i < command.count; ++i) {
          const auto& argument = command.arguments[i];
          scheduler_.log(Level::info, "    {}{}{}: {}",
                         argument.optional ? '[' : '<', argument.name,
                         argument.optional ? ']' : '>', argument.type);
          if (const auto* choices =
                  std::get_if<detail::ChoicePolicy>(&argument.policy)) {
            for (std::size_t choice = 0; choice < choices->count; ++choice) {
              scheduler_.log(Level::info, "      {}", choices->name(choice));
            }
          }
        }
      }
#endif
    }

    template <typename M>
    Status ModuleHelp(const M& module) {
      return scheduler_.template list<&CommandDispatcher::HelpReport>(
          *this, static_cast<std::uint32_t>(EntryOf(&module)));
    }

    // The help entry for module, which is registered.
    std::size_t EntryOf(const void* module) const {
      std::size_t index = 0;
      while (index < count_ && entries_[index].module != module) {
        ++index;
      }
      return index;
    }

    template <typename M>
    Status Handle(M& module, CommandArguments args, bool& diagnosed) {
      static constexpr const auto& commands =
          detail::CommandTable<M>::descriptors;
      if (args.empty()) {
        return ModuleHelp(module);
      }
      auto match = lazy_match(args[0], commands.size() + 1, [&](std::size_t i) {
        return std::string_view(i == commands.size() ? "help"
                                                     : commands[i].name);
      });
      if (match.status != Status::ok) {
        return match.status;
      }
      if (match.index == commands.size()) {
        if (args.size() != 1) {
          return Status::invalid_argument;
        }
        return ModuleHelp(module);
      }

      struct Call {
        M& module;
        const typename detail::CommandTable<M>::Descriptor& descriptor;
        ArgumentError error{};
        CommandArguments args;
      } call{module, commands[match.index], {}, args.subspan(1)};

      auto status = scheduler_.Invoke(
          {module.module_name(), commands[match.index].handler},
          [](void* argument) {
            auto& c = *static_cast<Call*>(argument);
            return c.descriptor.callback(c.module, c.args, c.descriptor,
                                         c.error);
          },
          &call);
      diagnosed = call.error.reason != nullptr;
#if TASUKI_LOGGING
      if (call.error.reason) {
        if (call.error.argument) {
          if (std::holds_alternative<detail::ChoicePolicy>(
                  call.error.argument->policy)) {
            scheduler_.log(Level::error, "{} {}: argument '{}': {} (status {})",
                           module.command_route(), call.descriptor.name,
                           call.error.argument->name, call.error.reason,
                           enum_name(status));
          } else {
            scheduler_.log(Level::error,
                           "{} {}: argument '{}' must be {} and within its "
                           "bounds (status {})",
                           module.command_route(), call.descriptor.name,
                           call.error.argument->name, call.error.argument->type,
                           enum_name(status));
          }
        } else {
          scheduler_.log(Level::error,
                         "{} {}: expected {} to {}"
                         " arguments, received {} (status {})",
                         module.command_route(), call.descriptor.name,
                         static_cast<std::uint32_t>(call.descriptor.required),
                         static_cast<std::uint32_t>(call.descriptor.count),
                         static_cast<std::uint32_t>(call.args.size()),
                         enum_name(status));
        }
      }
#endif
      return status;
    }

    void Error([[maybe_unused]] Status status) {
#if TASUKI_LOGGING
      const char* message = "handler failed";
      switch (status) {
        case Status::parse_error:
          message = "malformed command line";
          break;
        case Status::ambiguous_match:
          message = "ambiguous command or choice";
          break;
        case Status::not_found:
          message = "unknown command or choice";
          break;
        case Status::line_too_long:
          message = "command line too long";
          break;
        case Status::too_many_arguments:
          message = "too many arguments";
          break;
        case Status::busy:
          message = "command dispatcher busy";
          break;
        case Status::invalid_argument:
          message = "invalid command arguments";
          break;
        default:
          break;
      }
      scheduler_.log(Level::error, "{} (status {})", message,
                     enum_name(status));
#endif
    }

    SchedulerInterface<Event>& scheduler_;
    std::array<Entry, sizeof...(Modules)> entries_{};
    std::array<char, LineCapacity> buffer_{};
    std::array<std::string_view, ArgumentCapacity> arguments_{};
    std::size_t count_ = 0, argc_ = 0;
    bool busy_ = false, valid_ = true;
  };

  template <typename... Modules, typename Event>
  CommandDispatcher(ModuleList<Modules...>, SchedulerInterface<Event>&)
      -> CommandDispatcher<Event, ModuleList<Modules...>>;


}  // namespace tasuki::core
