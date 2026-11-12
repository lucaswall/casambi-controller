# Code standards

Binding on everyone working in this repository, human or agent. RULE 0 in `CLAUDE.md`
outranks everything here.

## Minimal by default

- Write the smallest thing that does the job. No abstraction, flag, or layer for a use
  case that does not exist yet.
- No commented-out code, ever. Git remembers it.

### Comments earn their place or they go

A comment is worth writing for exactly four reasons:

1. an edge case the code cannot show on its own,
2. something counter-intuitive, where the obvious reading is wrong,
3. a warning that something must not be changed without knowing why,
4. a constant or a pin choice whose value came from somewhere outside the file.

Everything else is bloat, and **bloat costs the same as a stale document or a dead
function**: it is one more thing a reader has to check against the code, and one more thing
that silently stops being true.

Three kinds show up again and again and are always wrong:

- **History.** "An earlier version did X", "this used to be Y". `git log` and `git blame`
  hold this, and hold it accurately.
- **The obvious.** Anything a reader gets from the line below it.
- **Over-fitting a fix.** A paragraph justifying a change, written while making it. The change
  needs a commit message, not a monument.

One line where one line does. **A file over ~20 % comment lines is explaining itself
twice**; measure it (`grep -cE '^\s*(//|/\*|\*)'`) rather than guessing, and cut rather
than justify.

- Delete dead things in the same commit that makes them dead — unused files, headers
  nothing includes, `make` targets nothing runs, obsolete instructions in docs.

## The protocol comes from public evidence, never from a guess

Casambi publishes no protocol. The goal is the best controller the public evidence supports, not
a copy of one library, so:

1. **casambi-bt 0.4.0b5 is the baseline** (github.com/lkempf/casambi-bt, Apache-2.0). It reverse
   engineered the Evolution protocol and drives real networks every day.
2. **A difference needs a named public source**: the official Android app as decompiled in the
   rankjie fork (github.com/rankjie/casambi-bt, Apache-2.0), an implementation tested on
   hardware, Casambi's own documentation, or a capture.
3. **A difference in the bytes sent to the mesh, or in which address the board connects to,** is
   either proven on hardware by a named source, or falls back to casambi-bt's behaviour by
   itself, logged, with no reflash.
4. **Code that differs says so where it differs**, in one line, with the source. Every
   difference is also listed under "State of the art" in `docs/protocol.md`, with its
   source and that source's licence.
5. **Expected protocol bytes in tests come from running casambi-bt's or the rankjie fork's code,
   or from a public capture.** Bytes from this site's own capture enter a tracked test only with
   every identifying value rewritten (RFC 7042 addresses, invented unit ids, uuids and names), and
   never as nonces, key material or ciphertext (RULE 0). Expected values of pure logic (formulas,
   curves, choice rules) are computed inside the test from the cited rule, whose source is named
   in the differences list.
6. **Code is never copied** from a repository whose licence is not MIT-compatible, or that has
   none: protocol facts are restated. Apache-2.0 sources are restated rather than copied, and
   credited in the README.

## The web page is load-bearing

It is opened from a phone, under the lights, often because Home Assistant is the thing not
working. Treat its design with the same seriousness as the radio path.

- **Never redraw over an edit in progress.** A slider being dragged keeps its position; rows are
  replaced when the *set* of lights changes, not on every poll.
- **Design for the list being long.** Thirty lights is a normal house: one compact line each.
- **Say what happened, not what failed.** "The link is down; held for 15 s and sent if it is back
  by then" beats a status code. If a command did not take effect, the page must not look as
  though it did.
- **Escape everything that came from somewhere else.** Unit and scene names come from the Casambi
  app. The page uses `textContent`, never `innerHTML`; JSON is built with ArduinoJson.

## The API is load-bearing too

Agents test and run this board through `docs/api.md`, often with no one watching the page.

- **Every route is declared once more.** A new endpoint goes in `include/api_routes.h` and in the
  spec in `include/openapi.h`, and is registered with `route()`; `test/test_api` fails otherwise.
  `docs/api.md` says what it is for.
- **Anything new worth reading gets a field.** A counter, a decision or a state the log reports
  goes in `/api/status` or the debug document as well, as a number or a name, not only as text in
  a log line.
- **An action's reply is a ticket, not a promise.** It says whether the command was taken; the
  journal says whether the light changed. Never answer "done" for something the board has not
  observed.
- **Null, not zero, for a new field not known yet.** An agent reads a 0 as a measurement.
- **The keys never leave.** Nothing under `/api` serves the network document, its keys or its id.

## Testing

Logic that does not touch hardware is tested on the desktop, where a failure costs a
second instead of a flash cycle.

```bash
make test          # pio test -e native
```

**Write the test first.** For anything with a definable input and output — the cipher, packet
framing, state bits, command planning, topic construction — add the failing test, then the code.

| Where | What | Tested by |
|---|---|---|
| `include/*.h` | Pure logic, no Arduino headers, header-only | `pio test -e native` |
| `src/*.cpp` | NimBLE, WiFi, TLS, MQTT, the web server, mbedTLS ECDH | On hardware, by looking |

`pio test` does not build `src/` for the native environment, so anything under test must
live in a header under `include/`. Keep it that way: it forces the hardware-independent half
of the codebase to stay hardware-independent.

The ECDH is the one cryptographic step the desktop cannot reach, so `src/ecdh.cpp` proves it at
every boot against the same library-generated vector (`P-256 self-test passed` in the banner).

### The tests that are not really tests

`test_topics` pins strings Home Assistant keys its entities on. It is not describing the code,
it is describing what must not change.

## Hardware code

- Reason in **GPIO numbers**, never silkscreen labels.
- Every pin choice and timing constant gets a one-line reason.
- For periodic work use `elapsed()` from `include/timing.h`, never `now >= last + interval` —
  that breaks on the `millis()` rollover. No `delay()` in `loop()`.
- The mesh task owns the radio. Anything else reads the shared model under `mesh::ModelLock`
  and asks for changes through `mesh::submit`, never by touching the session.
- Every blocking call the mesh task makes is bounded; the main loop restarts the board if the
  task stops going round (`kMeshStuckMs`), and the task restarts it if the loop stops
  (`kLoopStuckMs`), so whatever the loop blocks on must also be bounded, well inside that.

## Workflow

- **Never leave the repository dirty.** Commit and push a completed set of changes before
  moving on. When a new file appears, decide immediately whether it is tracked or
  gitignored, and act.
- **`.gitignore` is the real protection.** Every secret lives in an ignored path. `make check`
  only catches what gitignore cannot: a real address or credential typed into a file git would
  commit, tracked or not yet added. CI runs it first on every push.
- No git tags. Use the commit log to find a working state.

## Serial

Never run `pio device monitor` from a script, a `make` target, or an agent tool call: it
requires a TTY on stdin and orphans a process holding the port without one. Use
`make log` / `tools/serial_log.py`, which always exits and always closes the port.
