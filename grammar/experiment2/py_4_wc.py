import sys

WS = b" \t\n\r\x0b\x0c"


def count(data):
    lines = data.count(b"\n")
    words = len(data.split(None)) if data else 0
    return lines, words, len(data)


def main(argv):
    flags = set()
    files = []
    for arg in argv:
        if arg in ("-l", "-w", "-c"):
            flags.add(arg[1])
        elif arg.startswith("-"):
            print("wc: unknown option '%s'" % arg)
            return 2
        else:
            files.append(arg)
    if not flags:
        flags = {"l", "w", "c"}
    chosen = [i for i, f in enumerate("lwc") if f in flags]

    results = []
    for name in files:
        try:
            with open(name, "rb") as fh:
                data = fh.read()
        except OSError:
            results.append((name, None))
            continue
        results.append((name, count(data)))

    read_ok = [r for _, r in results if r is not None]
    if len(chosen) == 1 and len(files) == 1:
        width = 1
    else:
        width = max(1, len(str(sum(r[2] for r in read_ok))))

    def line(counts, name):
        return " ".join(str(counts[i]).rjust(width) for i in chosen) + " " + name

    out = []
    status = 0
    for name, r in results:
        if r is None:
            out.append("wc: %s: No such file or directory" % name)
            status = 1
        else:
            out.append(line(r, name))
    if len(files) > 1:
        totals = tuple(sum(r[i] for r in read_ok) for i in range(3))
        out.append(line(totals, "total"))
    for o in out:
        print(o)
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
