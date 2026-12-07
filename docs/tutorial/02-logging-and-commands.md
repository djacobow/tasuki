# Logging and commands on your computer

Run the [host console](../../examples/console/console.cpp) from the Tasuki
checkout:

```sh
python3 tools/app.py setup build/console --app examples/console
meson compile -C build/console
./build/console/console
```

At its prompt, enter `help`, then `console echo "hello world"`. The echo
handler receives one argument and logs `hello world`. Type `console exit`
to return to your shell.

What you type comes back marked `> `, and a command's reply is printed bare,
with its warnings and errors marked `! `:

```text
> console echo "hello world"
hello world
> console exit extra
! console exit: expected 0 to 0 arguments, received 1 (status invalid_argument)
```

Lines that aren't a reply to you, such as the startup message, keep the full
log prefix (timestamp, level and where they came from), so they never look
like part of an answer. Enter `log format timestamped` to see every line that
way, and `log level warning` to hide the routine ones; both last until the
program exits ([IO-015-19](../spec/io.md#io-015-19)).

## Add a command

In `examples/console/console.cpp`, add this member to `app::Console`:

```cpp
core::Status Greet(std::string_view name) {
  I_("Hello, {}!", name);
  return core::Status::ok;
}
```

Add its descriptor to the existing array in `commands()`, beside `Echo`
and `Exit`:

```cpp
TASUKI_COMMAND(Console, Greet, "greet", "Greet someone", core::arg("name"))
```

Rebuild with `meson compile -C build/console` and run the program again.
Enter `console greet "Ada Lovelace"`. The log should contain
`Hello, Ada Lovelace!`. Try `console greet` alone to see the dispatcher's
[argument check](../../PROJECT.md#core-026). Type `console exit` when finished.

## How a line reaches your module

In `main()`, the terminal supplies a **command source** to the Application
and a **subscriber** to the logger. The source dispatches each complete
line to the named module and handler. The handler's `I_(...)` is its reply:
it goes straight back to the terminal the command came from. Log lines from
anywhere else (a task, an interrupt) are queued, and the subscriber sends them
to every terminal when the scheduler has time
([where a log call goes](../../PROJECT.md#core-024-18)). This app uses stdin
and stdout. The board console uses the same line handler over a serial port.

See the [command guide](../guides/core-api.md#commands) for argument types,
bounds, and choices. To try the console on hardware, [build Blinky](03-hardware-console.md).
