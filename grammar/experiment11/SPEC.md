# Whole-program spec: two programs

Write both programs in full. Behaviour must match this spec exactly, byte for byte, because it is tested automatically.

## Program 1: `wc` (a clone of the Unix word count tool)

Usage: `wc [-l] [-w] [-c] FILE...` (arguments come from the program's command-line arguments; the program name is not one of them).

- Flags may appear anywhere among the arguments, in any order, any number of times. Any other argument starting with `-` is an unknown option: print `wc: unknown option 'ARG'` (one line) and exit with code 2 without reading any files.
- With no flags, show lines, words and bytes. With flags, show only the chosen counts, always in the order lines, words, bytes.
- Lines = number of `\n` bytes. Words = maximal runs of non-whitespace (whitespace is space, tab, `\n`, `\r`, vertical tab, form feed). Bytes = file size in bytes.
- For each file, in argument order, print one line: the chosen counts, then the file name, separated by single spaces. Each count is right-aligned (padded on the left with spaces) to width W.
- W is 1 when exactly one count is shown and exactly one file is given. Otherwise W is the number of decimal digits in the sum of the byte sizes of all files that could be read (at least 1).
- If a file can't be read, print `wc: NAME: No such file or directory` for that file instead of its line and carry on. (Only the missing-file case is tested.)
- With more than one file, finish with a line for the totals over the files that were read, with the name `total`.
- Exit code 1 if any file couldn't be read, else 0.

## Program 2: an HTTP/1.1 server

Usage: `server PORT [N]`. Listen on 127.0.0.1:PORT. With N, stop after handling N connections and exit 0; without N, run forever. If PORT isn't a number, print `usage: server PORT [N]` and exit 2.

Each connection carries one request and gets one response, then is closed.

Reading the request:
- Read until the blank line `\r\n\r\n` that ends the head. The head is a request line, then header lines, separated by `\r\n`.
- The request line is `METHOD SP TARGET SP VERSION` with exactly three parts separated by single spaces, and VERSION starting with `HTTP/1.`. Otherwise respond 400.
- Each header line is `Name: value`. Names are case-insensitive. A line with no `:` is a 400. Values have surrounding whitespace removed.
- If there is a `Content-Length` header, read exactly that many bytes of body (some may already have arrived with the head). A Content-Length that isn't a non-negative integer is a 400. No Content-Length means an empty body.

Routing:
- `GET /` → 200, body `hello\n`
- `GET /hello/NAME` → 200, body `hello, NAME\n` (NAME is the rest of the target, as is)
- `POST /echo` → 200, body is the request body
- any other GET or POST target → 404, body `not found: TARGET\n`
- any other method → 405, body `method not allowed\n`
- a 400 has body `bad request\n`

Every response is exactly:
```
HTTP/1.1 CODE REASON\r\n
content-type: text/plain\r\n
content-length: LEN\r\n
connection: close\r\n
\r\n
BODY
```
REASON is `OK`, `Bad Request`, `Not Found` or `Method Not Allowed`. LEN is the body's length in bytes.

After writing each response, print one line to standard output: `CODE METHOD TARGET` (for a 400, print `400 - -`).
