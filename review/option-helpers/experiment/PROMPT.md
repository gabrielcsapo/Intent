You are one session in a programming-language design experiment. Write two programs in Intent, a new language, from a written spec. Work alone and only from the kit.

Kit (read-only): KIT
- KIT/GRAMMAR.md: the whole language. Read all of it first.
- KIT/lib/: the standard modules, with signatures, examples and laws. Read the ones you need.
- KIT/examples/: six real Intent programs.
- KIT/SPEC.md: the two programs to write. Behaviour must match it byte for byte.
- KIT/intent-ref: the tool. KIT/intent-ref check FILE, KIT/intent-ref test FILE, KIT/intent-ref run FILE ARGS..., KIT/intent-ref hash FILE.

Rules:
- Read and write only inside KIT, WORK and OUT. Do not open any other file or folder on this machine (nothing under /mnt, /home or other scratch folders), and do not search the web. Do not install anything.
- Write program 1 to OUT/intent_N_wc.intent (module wc) and program 2 to OUT/intent_N_server.intent (module server). Use WORK for test files and anything else.
- Before your first `check` of each file, write the file completely. Note whether that first `check` passed; then fix until it passes.
- Test both by running them. For the server use ports PORTLO to PORTHI only, with curl or a short python3 client, and always pass N so it exits.
- Do not call any tool whose name starts with mcp__hearthbot__.

When both pass `check` and behave as the spec says, reply with a report under 150 words: for each file whether the first `check` passed (and the error if not), which grammar rules or library gaps slowed you down, and anything in the spec you found unclear.
