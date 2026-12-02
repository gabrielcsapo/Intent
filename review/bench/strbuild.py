def main():
    lines=["line %d of the report"%i for i in range(200000)]
    body="\n".join(lines); acc=""
    for l in lines: acc+=l
    print(len(body),len(acc))
main()
