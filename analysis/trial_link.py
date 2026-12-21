#!/usr/bin/env python3
"""What does a firmware need from the PHY library? Link it without.

Given an ESP-IDF build directory that has been built (so that every
object and archive of the link exists), repeats the final link with
the named libraries left out (default: libphy.a) and lists the
references that stay undefined, with the object and function each
comes from. Unlike consumers.py, which lists every import of every
linked archive member, this is what the linker itself asks for after
section garbage collection: the symbols a replacement has to define
for this firmware, and nothing else.

  analysis/trial_link.py build/radio/tx_stock_orig
  analysis/trial_link.py --without libphy.a,librtc.a BUILD_DIR
  analysis/trial_link.py --with build/x/libstub.a BUILD_DIR

--with adds objects or archives in place of what was removed (to try a
replacement: the list must come out empty). --map keeps the map file
of the trial link. Nothing in the build directory is changed; output
goes to build/trial_link/.
"""

import argparse
import os
import re
import shlex
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cedar import env  # noqa: E402


def link_command(bd):
    with open(os.path.join(bd, "build.ninja")) as f:
        text = f.read()
    m = re.search(r"^build (\S+\.elf): (CXX|C)_EXECUTABLE_LINKER\S* (.*?)\n((?:  .*\n)+)", text, re.M)
    if not m:
        raise SystemExit("no executable link statement in build.ninja")
    inputs = m.group(3).split(" | ")[0].split(" || ")[0]
    var = dict(re.findall(r"^  (\w+) = (.*)$", m.group(4), re.M))
    with open(os.path.join(bd, "CMakeFiles", "rules.ninja")) as f:
        rules = f.read()
    cc = re.search(r"command = \$PRE_LINK && (\S+) ", rules).group(1)
    words = [cc]
    for part in (var.get("FLAGS", ""), var.get("LINK_FLAGS", ""), inputs,
                 var.get("LINK_PATH", ""), var.get("LINK_LIBRARIES", "")):
        words += shlex.split(part.replace("$:", ":"))
    return words


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("build_dir")
    ap.add_argument("--without", default="libphy.a",
                    help="comma-separated archive file names to leave out")
    ap.add_argument("--with", dest="add", action="append", default=[],
                    help="object or archive to link instead (repeatable)")
    ap.add_argument("--map", action="store_true", help="keep the map of the trial link")
    ap.add_argument("--raw", action="store_true", help="print the linker's messages as they are")
    args = ap.parse_args()
    bd = os.path.abspath(args.build_dir)
    out = os.path.join(env.REPO, "build", "trial_link", os.path.basename(bd))
    os.makedirs(out, exist_ok=True)
    drop = set(args.without.split(",")) if args.without else set()

    cmd, removed = [], set()
    for w in link_command(bd):
        if os.path.basename(w) in drop:
            removed.add(os.path.basename(w))
            continue
        if w.startswith("-Wl,--Map="):
            if args.map:
                cmd.append("-Wl,--Map=" + os.path.join(out, "trial.map"))
            continue
        if w == "-Wl,--cref":
            continue
        cmd.append(w)
    cmd += [os.path.abspath(a) for a in args.add]
    cmd += ["-o", os.path.join(out, "trial.elf"), "-Wl,--warn-unresolved-symbols"]
    for d in sorted(drop - removed):
        print(f"note: {d} is not on the link line", file=sys.stderr)

    r = subprocess.run(cmd, cwd=bd, capture_output=True, text=True)
    if args.raw:
        sys.stdout.write(r.stderr)
        return
    refs, where, other = {}, None, []
    for line in r.stderr.splitlines():
        m = re.search(r"([^\s:()]+\.a)\(([^)]+)\):.* in function .(\S+?).:", line)
        if m:
            where = (os.path.basename(m.group(1)), m.group(2), m.group(3))
            continue
        m = re.search(r"undefined reference to .([^'’]+)", line)
        if m:
            n = re.search(r"([^\s:()/]+\.a)\(([^)]+)\)", line)
            obj = (os.path.basename(n.group(1)), n.group(2)) if n else (where or ("?", "?"))[:2]
            fn = where[2] if where and where[:2] == obj else "?"
            refs.setdefault(m.group(1), set()).add(f"{obj[0]}({obj[1]}):{fn}")
            continue
        if line.strip() and "more undefined references" not in line:
            other.append(line)
    print(f"{len(refs)} symbols undefined without {', '.join(sorted(removed)) or 'nothing'}"
          f" (linker exit status {r.returncode}):")
    for s in sorted(refs):
        print(f"  {s:32s} {' '.join(sorted(refs[s]))}")
    if other:
        print("other linker messages:")
        for line in other[:40]:
            print("  " + line)


if __name__ == "__main__":
    main()
