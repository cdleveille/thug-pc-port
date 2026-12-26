#!/usr/bin/env python3
"""Every GL function the renderer calls is listed in src/gpu/gl_thread.c.

The renderer's GL calls are made on the GL thread (src/gpu/gl_thread.h). One
that is missing there would go to the driver from the executor's thread, which
has no context: nothing happens, or it crashes, and only when the thread is on.

Usage: gl_thread_list.py [src/gpu]
"""
import pathlib
import re
import sys

COMMENT_OR_STRING = re.compile(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\\n])*"', re.S)


def code(path):
    return COMMENT_OR_STRING.sub(" ", path.read_text(encoding="utf-8"))


def main():
    default = pathlib.Path(__file__).resolve().parent.parent / "src" / "gpu"
    folder = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else default
    thread = folder / "gl_thread.c"

    listed = set(re.findall(r"\bF\((?:[\w ]+\*?, *)?([A-Z]\w*), *\d+,", code(thread)))
    if len(listed) < 50:
        sys.exit(f"{thread}: only {len(listed)} functions found; has its format changed?")

    missing = []
    for path in sorted(folder.glob("*.c")):
        if path == thread:
            continue
        for number, line in enumerate(code(path).splitlines(), 1):
            for name in re.findall(r"\bgl([A-Z]\w*) *\(", line):
                if name not in listed:
                    missing.append(f"{path.name}: gl{name}")
    if missing:
        print("not in src/gpu/gl_thread.c (QUEUED, WAITED or ANSWERED):")
        for m in sorted(set(missing)):
            print("  " + m)
        return 1
    print(f"{len(listed)} GL functions listed, none missing")
    return 0


if __name__ == "__main__":
    sys.exit(main())
