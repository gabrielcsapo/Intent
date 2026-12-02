import sys


def main(argv):
    flags = set()
    files = []
    for arg in argv:
        if arg in ("-l", "-w", "-c"):
            flags.add(arg[1])
        elif arg.startswith("-"):
            sys.stderr.write("wc: unknown option '%s'\n" % arg)
            return 2
        else:
            files.append(arg)

    chosen = [k for k in ("l", "w", "c") if k in flags] or ["l", "w", "c"]

    results = []  # (name, counts dict) or (name, None) on error
    for name in files:
        try:
            with open(name, "rb") as f:
                data = f.read()
        except OSError:
            results.append((name, None))
            continue
        counts = {"l": data.count(b"\n"), "w": len(data.split()), "c": len(data)}
        results.append((name, counts))

    if len(chosen) == 1 and len(files) == 1:
        width = 1
    else:
        total_bytes = sum(c["c"] for _, c in results if c is not None)
        width = len(str(total_bytes))

    def line(counts, name):
        return " ".join(str(counts[k]).rjust(width) for k in chosen) + " " + name

    out = sys.stdout
    status = 0
    totals = {"l": 0, "w": 0, "c": 0}
    for name, counts in results:
        if counts is None:
            out.flush()
            sys.stderr.write("wc: %s: No such file or directory\n" % name)
            sys.stderr.flush()
            status = 1
            continue
        for k in totals:
            totals[k] += counts[k]
        out.write(line(counts, name) + "\n")
    if len(files) > 1:
        out.write(line(totals, "total") + "\n")
    out.flush()
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
