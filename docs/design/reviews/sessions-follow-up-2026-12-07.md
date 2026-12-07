# Console sessions implementation review, 2026-12-07

**I’d request changes before merging.** The working tree fixes the timer ownership race, delayed wire-loopback result, display bus release, terminal redraw, and truncated statistics from the first implementation review. Two merge blockers remain. Input-overrun recovery can still consume space promised to an accepted command, and seven new tests fail in the logging-disabled CI configuration. [Previous review](sessions-2026-12-07.md)

Reviewed `sessions` at `9cbbe97` against `main` at `626da0c`, including all 42 modified tracked files and the untracked prior review. The implementation findings below refer to the working tree. The tracked patch fingerprint was `555605820117` from `git diff --binary HEAD | sha256sum`.

## Findings

### 1. High · The input-overrun notice can consume the next command’s reply budget

I reproduced this with the real `StreamSet` and the repository’s fake stream. After an input overrun, the port had exactly 512 writable bytes. In one poll it found the recovery delimiter, wrote the 41-byte overrun notice, and accepted the following command with only 471 bytes left. Its echo and reply totaled exactly 512 bytes. The last line returned `full`, and the over-budget counter remained zero. The revised erase accounting fixes the ordinary split-input case. Here, the write that consumes the reservation is `Notices(state)`, after `CanReply()` has already succeeded. [Recovery and admission](../../../lib/console/console.hpp#L487) · [IO-015-17](../../spec/io.md#io-015-17) · [IO-015-18](../../spec/io.md#io-015-18)

Recheck room after emitting the recovery notice, before consuming the next whole command. Extend the overrun regression with the recovery delimiter and the next command in the same input chunk. Assert both that the command waits and that its final reply byte arrives after the port drains.

### 2. High · The logging-disabled CI configuration fails seven sessions tests

I compiled and ran the working-tree sessions suite both ways. With logging enabled, all 29 cases passed. With `TASUKI_LOGGING=0`, 7 of 13 cases failed, across 13 assertions. The new cases sit below the existing logging-only block and expect rendered output, drop markers, or an over-budget count caused by a log call. Disabled severity macros discard those calls. In the redraw case, the diagnostic write that triggers the test’s reconnect never happens. CI explicitly runs this configuration. [New tests](../../../tests/sessions/sessions.cpp#L851) · [CI configuration](../../../.github/workflows/build.yml#L48) · [CORE-023-02](../../../PROJECT.md#core-023-02)

Keep ownership and state assertions in both builds where possible. Gate assertions that require a rendered record, or drive the transport operation directly when testing a property such as connection-checked redraw. A disabled-build test should still demonstrate that a command executes and releases its resources with logging compiled out.

### 3. Medium · The first listing on a new connection can inherit the old connection’s busy status

I stalled a listing, reconnected the stream, and dispatched a new listing before the scheduler’s next background turn. It returned `busy`. The fixed port owns one listing. Admission checks `listing.active()`, while only a later background step retires an expired owner. A newly connected operator can therefore have their first `help` or `board stats` rejected. The existing reconnect test gives cleanup several turns before sending the new command. [Listing admission](../../../lib/core/schedule/scheduler.hpp#L862) · [Cleanup](../../../lib/core/schedule/scheduler.hpp#L795) · [Existing test](../../../tests/sessions/sessions.cpp#L534) · [CORE-014-06](../../../PROJECT.md#core-014-06) · [IO-015-23](../../spec/io.md#io-015-23)

Retire the expired listing on connection change or during admission before checking for a conflicting owner. Test an immediate first command and verify that its new listing completes exactly once.

### 4. Medium · Console output bypasses the documented no-logger policy

Logging compiled out and logging compiled in without an attached logger are separate supported configurations. In an application built with the public commands-only factory and logging compiled in, I sent `probe say` on a non-echoing stream. The handler ran once and the stream received both `> probe say` and `said once`. CORE-023-02 specifies that an application with no attached logger discards log calls. The session route writes directly to the port before the `NoLogging` policy sees the record. [Application factory](../../../lib/core/schedule/application.hpp#L141) · [Log routing](../../../lib/core/schedule/scheduler.hpp#L1194) · [CORE-023-02](../../../PROJECT.md#core-023-02) · [CORE-024-18](../../../PROJECT.md#core-024-18)

Choose the contract explicitly. Independent command replies would be a reasonable feature. If intended, narrow the no-logger clause to diagnostic output, update the public API comment, and test the full configuration matrix. If existing callers can rely on silent commands, preserve that behavior in routing.

### 5. Medium · Overrun recovery bypasses the scheduler’s per-poll input limit

Normal parsing budgets 512 input bytes per port. The overflow flush consumes the entire ring before that budget is initialized, and the delimiter search can consume another whole ring. A full 1 KiB UART ring therefore exceeds the published bound in a single console callback, delaying service of other ports during the overload that the recovery path is meant to handle. Carry one byte allowance across flushing, delimiter search, and normal parsing, and persist recovery progress to the next poll. A host regression can assert the maximum bytes consumed per call on a 1 KiB provider while B submits a command. [Flush](../../../lib/console/console.hpp#L476) · [Delimiter search](../../../lib/console/console.hpp#L552) · [SVC-003-03](../../spec/services.md#svc-003-03)

### 6. Medium · Replaying a live listing by line number can skip the failure row

`machine_check status` reads a fresh snapshot on every listing step and inserts an error row at the beginning if a failure has occurred. Suppose the healthy “Phase” row fits and the port then stalls. If the machine check fails before the next step, the listing skips its first row as already delivered. That now skips the failure and prints “Phase” a second time. The automatic diagnostic is separately filtered and can be dropped. Capture this report’s snapshot when the command starts, or keep a stable row layout across retries. Test a health transition after the first row has been accepted. [Report layout](../../../lib/machine_check/module.hpp#L66) · [Listing replay](../../../lib/core/schedule/scheduler.hpp#L1185) · [CORE-014-07](../../../PROJECT.md#core-014-07)

## Naming and the earlier findings

I’d keep the revised `ConsolePort`, `ReplyTo::port`, and `InputLine::reply_to`. The port survives a reconnect, the session ends, and the reply address expires. Those names now predict the behavior. `plain` and `timestamped` also tell the operator what changes on screen. The remaining ambiguity is the module named `Console` and instantiated as `terminal` even when it serves several ports. I’d call that object the **console service** in diagrams and use `console_service` in examples. The existing `tasuki/console` binding and `Stream` transport name work as they stand. Two descriptions still call the selected format “session” or “standard.” [IO-015 glossary](../../spec/io.md#io-015-20) · [Example instance](../../../platform/stm32/boards/nucleo_console.hpp#L26) · [Fixture description](../sessions.md#phasing-and-acceptance-tests) · [TODO](../../../TODO.md#console-sessions)

The revised timer guards admission and replacement together. The display releases its lease before reporting, the wire adapter retains its pending result, redraw writes carry the connection ID, and transport statistics now fit in three rows. CORE-005-05 also makes an explicit policy decision: a delayed result may be dropped and marked after two seconds. I assessed the changes against that revised contract. [Timer](../../../platform/stm32/boards/board.hpp#L73) · [Display](../../../lib/drivers/adapters/ssd1306.hpp#L133) · [Delayed-result contract](../../../PROJECT.md#core-005-05)

## Validation scope

The focused runs compiled the current sources into temporary binaries outside the shared build tree. The reply-budget, immediate-reconnect, and no-attached-logger findings were reproduced on the host. The per-poll bound and changing listing layout were established by code inspection. The separate full test run, ARM builds, and physical hardware results are outside this report’s validation.
