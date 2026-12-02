import sys


def main(argv):
    flags = set()
    files = []
    for arg in argv:
        if arg in ("-l", "-w", "-c"):
            flags.add(arg[1])
        elif arg.startswith("-"):
            print("wc: unknown option '%s'" % arg, file=sys.stderr)
            return 2
        else:
            files.append(arg)

    chosen = [k for k in ("l", "w", "c") if k in flags] or ["l", "w", "c"]

    results = []  # (name, counts dict) or (name, None) for unreadable
    failed = False
    for name in files:
        try:
            with open(name, "rb") as f:
                data = f.read()
        except OSError:
            results.append((name, None))
            failed = True
            continue
        results.append((name, {
            "l": data.count(b"\n"),
            "w": len(data.split()),
            "c": len(data),
        }))

    read = [c for _, c in results if c is not None]
    if len(chosen) == 1 and len(files) == 1:
        width = 1
    else:
        width = max(1, len(str(sum(c["c"] for c in read))))

    out = sys.stdout
    for name, counts in results:
        if counts is None:
            out.flush()
            print("wc: %s: No such file or directory" % name, file=sys.stderr)
            continue
        out.write(" ".join(str(counts[k]).rjust(width) for k in chosen) + " " + name + "\n")

    if len(files) > 1:
        totals = {k: sum(c[k] for c in read) for k in ("l", "w", "c")}
        out.write(" ".join(str(totals[k]).rjust(width) for k in chosen) + " total\n")

    out.flush()
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
