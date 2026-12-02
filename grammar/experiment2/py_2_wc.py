import sys

FLAGS = {"-l": "lines", "-w": "words", "-c": "bytes"}
ORDER = ["lines", "words", "bytes"]


def count(data):
    return {
        "lines": data.count(b"\n"),
        "words": len(data.split()),  # bytes.split() splits on space, \t, \n, \r, \v, \f
        "bytes": len(data),
    }


def main(args):
    chosen = set()
    files = []
    for arg in args:
        if arg in FLAGS:
            chosen.add(FLAGS[arg])
        elif arg.startswith("-"):
            print("wc: unknown option '%s'" % arg)
            return 2
        else:
            files.append(arg)
    shown = [k for k in ORDER if k in chosen] if chosen else list(ORDER)

    results = []  # (name, counts or None)
    for name in files:
        try:
            with open(name, "rb") as f:
                data = f.read()
        except OSError:
            results.append((name, None))
            continue
        results.append((name, count(data)))

    read_ok = [c for _, c in results if c is not None]
    total = {k: sum(c[k] for c in read_ok) for k in ORDER}

    if len(shown) == 1 and len(files) == 1:
        width = 1
    else:
        width = max(1, len(str(total["bytes"])))

    def line(counts, name):
        return " ".join([str(counts[k]).rjust(width) for k in shown] + [name])

    status = 0
    for name, counts in results:
        if counts is None:
            print("wc: %s: No such file or directory" % name)
            status = 1
        else:
            print(line(counts, name))
    if len(files) > 1:
        print(line(total, "total"))
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
