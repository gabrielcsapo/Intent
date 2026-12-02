You are writing two programs in Intent, a new programming language. Work only inside the folder KIT (given below); do not read or list anything outside it, and do not look for other attempts at these programs.

In KIT you have:
- GRAMMAR.md: the language, its rules and its standard library.
- lib/: the standard library modules, as Intent source.
- examples/: some programs written in Intent.
- intent-ref: the tool. `./intent-ref check FILE` checks a program, `./intent-ref test FILE` runs its tests, `./intent-ref run FILE ARGS...` runs it, `./intent-ref fmt FILE` prints it in its one written form (`--write` rewrites the file).
- SPEC.md: what the two programs must do, byte for byte.

Write `KIT/wc.intent` and `KIT/server.intent` to SPEC.md. Use the tool as much as you like to check, test and run them (for the server, you can run it in the background with a connection count and talk to it with python3 or curl). When both pass `check` and behave as the spec says, run `./intent-ref fmt FILE --write` on each.

Keep a log in `KIT/log.md` as you go: every `check` run, with the exact errors and warnings it printed and what you changed for each. At the end, add three lines: how many `check` runs each file needed before it first passed, which rules or messages you found unclear, and anything in GRAMMAR.md you had to guess at.

Your final message: the two file paths, the check-run counts, and a short list of what tripped you up.
