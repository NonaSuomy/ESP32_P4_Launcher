"""A file as a C array, as `xxd -i` writes it (NetSurf's Makefile makes the Duktape start-up scripts so).

    python js_inc.py <in> <out.inc> <name>     -> unsigned char <name>[] = {...}; unsigned int <name>_len
"""
import sys


def main():
    src, out, name = sys.argv[1:4]
    data = open(src, "rb").read()
    rows = [", ".join("0x%02x" % c for c in data[i:i + 12]) for i in range(0, len(data), 12)]
    with open(out, "w", newline="\n") as f:
        f.write("unsigned char %s[] = {\n  %s\n};\nunsigned int %s_len = %d;\n"
                % (name, ",\n  ".join(rows), name, len(data)))


if __name__ == "__main__":
    main()
