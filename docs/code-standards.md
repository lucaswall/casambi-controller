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

## The protocol is ported, not invented

The Casambi Evolution protocol is undocumented. Everything this firmware knows about it comes
from the casambi-bt Python library (github.com/lkempf/casambi-bt), which reverse engineered it
and drives real networks every day. So:

- **Match it byte for byte.** Expected bytes in `test/test_crypto` and `test/test_protocol` were
  produced by running that library's own code on the same inputs. A test that disagrees with the
  library is wrong until a capture from a real network says otherwise.
- **Where this firmware differs from the library, say so where it differs**, with the reason.
  The deliberate differences today: a unit state that runs past the packet end is refused rather
  than truncated; the first read's version byte is masked rather than matched; an authentication
  answer of `06` fails the attempt; an incoming packet counter that does not rise is refused; a
  network with an empty key store is refused; a full cloud answer at the revision already held
  counts as up to date.
- New behaviour (a packet type, a control type) starts as a test with bytes from the library or
  from a capture, never from a guess.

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
