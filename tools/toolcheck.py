#!/usr/bin/env python3
"""the C build tools against the python ones they replace.

0.3.21 is the entry that is easy to miss and blocks everything: six of
this project's build tools are python, and a self-hosting machine has no
python and is not getting one. so each becomes a C program, and each
swap is a chance to change the build's output by accident.

so while both exist, both run, and the output is compared. that is the
same argument as every other check here: the old implementation is the
oracle, and it is the only thing that knows the details nobody wrote
down.

when a python tool goes away, its case here goes with it, and what is
left is a C tool checked against nothing, which is why the C ones are
introduced *beside* the python ones rather than instead of them.

usage:  tools/toolcheck.py
"""
import re, subprocess, sys, os, tempfile, random, shutil

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")


def run(args, **kw):
    return subprocess.run(args, capture_output=True, cwd=ROOT, **kw)


def main():
    """the checks, in a directory that is thrown away afterwards.

    that last part is not tidiness. two of these build whole filesystem
    images, two fat32 images of 64 MiB apiece, and two ext4 ones,
    and `make kselftest` runs this on every commit, so a run that leaves its
    working directory behind leaves a tenth of a gigabyte behind with
    it. a hundred runs later /tmp is full and what fails is something
    else entirely, a long way from here."""
    work = tempfile.mkdtemp()
    try:
        return check(work)
    finally:
        shutil.rmtree(work, ignore_errors=True)


def deep_tree(work):
    """a tree whose first directory holds more names than come before it
    in the root, with a directory and a file after it: the shape that a
    formatter sharing one list between a directory and its children
    copies the first directory of and drops the rest of, without a word.
    mkext4 and mkfat both did, until busybox's names in /bin took /lib,
    /sbin and /usr off the selftests' disk"""
    root = os.path.join(work, "deeptree")
    os.makedirs(os.path.join(root, "a", "inner"))
    for i in range(40):
        with open(os.path.join(root, "a", "f%02d" % i), "w") as f:
            f.write("number %d of the first directory\n" % i)
    with open(os.path.join(root, "a", "inner", "deep.txt"), "w") as f:
        f.write("a directory in the first directory\n")
    os.makedirs(os.path.join(root, "b"))
    with open(os.path.join(root, "b", "after.txt"), "w") as f:
        f.write("a directory after it\n")
    with open(os.path.join(root, "z.txt"), "w") as f:
        f.write("and a file after that\n")
    return root


def check(work):
    ours = os.path.join(ROOT, "bin", "tests", "bin2c")
    if not os.path.exists(ours):
        print("  bin/tests/bin2c is not built")
        return 1

    bad = 0
    checked = 0
    rng = random.Random(20250821)

    cases = {
        "empty": b"",
        "one byte": b"\x00",
        # eleven, twelve and thirteen: twelve to a line, so the row
        # either side of the boundary is where a rewrite gets it wrong
        "eleven": bytes(range(11)),
        "twelve": bytes(range(12)),
        "thirteen": bytes(range(13)),
        "high bytes": bytes([0x80, 0xff, 0x7f, 0x00] * 5),
        "random": rng.randbytes(4000),
    }
    # and the real one, which is the only input that actually matters
    real = os.path.join(ROOT, "arch", "x86_64", "trampoline.asm")
    if os.path.exists(real):
        out = os.path.join(work, "trampoline.bin")
        if run(["nasm", "-f", "bin", real, "-o", out]).returncode == 0:
            cases["the trampoline"] = open(out, "rb").read()

    for name, data in cases.items():
        path = os.path.join(work, "case.bin")
        open(path, "wb").write(data)
        theirs = run(["python3", "tools/bin2c.py", "smp_trampoline", path])
        mine = run([ours, "smp_trampoline", path])
        if theirs.stdout != mine.stdout:
            print("  bin2c differs on %s" % name)
            t = theirs.stdout.decode().splitlines()
            m = mine.stdout.decode().splitlines()
            for i in range(max(len(t), len(m))):
                a = t[i] if i < len(t) else "(nothing)"
                b = m[i] if i < len(m) else "(nothing)"
                if a != b:
                    print("      python: %s" % a)
                    print("      ours:   %s" % b)
                    break
            bad += 1
        checked += 1

    ours = os.path.join(ROOT, "bin", "tests", "checkfmt")
    if os.path.exists(ours):
        # the kernel, named the way the makefile names it: the portable
        # list out of sources.mk, and arch/ beside it
        listed = re.search(r"^KERNEL_PORTABLE\s*:?=\s*(.*)$",
                           open(os.path.join(ROOT, "sources.mk")).read(),
                           re.M).group(1).split()
        trees = [("the kernel", listed + ["arch"])]
        # and a tree written to be wrong in every way the formatter can
        # be wrong, since a checker that agrees about a clean tree has
        # agreed about nothing
        bad_tree = os.path.join(work, "badfmt")
        os.makedirs(bad_tree, exist_ok=True)
        open(os.path.join(bad_tree, "a.c"), "w").write(
            'void f(void) {\n'
            '    kprintf("%5.2f\\n", x);\n'
            '    kprintf("%+d and %hhu\\n", a, b);\n'
            '    kprintf("%-8s %08lx %zu %% %p\\n", s, v, n, p);\n'
            '    kprintf("%04o %*s and %-*X\\n", m, w, s, w, x);\n'
            '    panic("%e and %S", q, r);\n'
            '    asm volatile("mov %%rax, %%rbx");\n'
            '}\n')
        trees.append(("badfmt", [bad_tree]))

        for label, tree in trees:
            theirs = run(["python3", "tools/checkfmt.py"] + tree)
            mine = run([ours] + tree)
            if theirs.stderr != mine.stderr \
                    or theirs.returncode != mine.returncode:
                print("  checkfmt differs on %s" % label)
                t = theirs.stderr.decode().splitlines()
                m = mine.stderr.decode().splitlines()
                for i in range(max(len(t), len(m))):
                    a = t[i] if i < len(t) else "(nothing)"
                    b = m[i] if i < len(m) else "(nothing)"
                    if a != b:
                        print("      python: %s" % a)
                        print("      ours:   %s" % b)
                        break
                bad += 1
            checked += 1

    ours = os.path.join(ROOT, "bin", "tests", "gensyms")
    elf = os.path.join(ROOT, "bin", "velvet")
    if os.path.exists(ours) and os.path.exists(elf):
        for args in (["--stub"], [elf]):
            theirs = run(["python3", "tools/gensyms.py"] + args)
            mine = run([ours] + args)
            if theirs.stdout != mine.stdout:
                print("  gensyms differs on `%s`" % " ".join(args))
                t = theirs.stdout.decode().splitlines()
                m = mine.stdout.decode().splitlines()
                for i in range(max(len(t), len(m))):
                    a = t[i] if i < len(t) else "(nothing)"
                    b = m[i] if i < len(m) else "(nothing)"
                    if a != b:
                        print("      python: %s" % a)
                        print("      ours:   %s" % b)
                        break
                bad += 1
            checked += 1

        # and --check, both when the table is good and when it is stale.
        # the stale answer is the one that matters: a checker that only
        # agrees about success has agreed about nothing
        table = os.path.join(work, "ksyms.c")
        open(table, "wb").write(run([ours, elf]).stdout)
        for label, mangle in (("current", False), ("stale", True)):
            if mangle:
                text = open(table).read()
                at = text.index("{ 0x")
                text = text[:at + 6] + ("0" if text[at + 6] != "0" else "1") \
                    + text[at + 7:]
                open(table, "w").write(text)
            theirs = run(["python3", "tools/gensyms.py", "--check", elf, table])
            mine = run([ours, "--check", elf, table])
            if theirs.returncode != mine.returncode \
                    or theirs.stderr != mine.stderr:
                print("  gensyms --check differs on a %s table: "
                      "python rc=%d, ours rc=%d"
                      % (label, theirs.returncode, mine.returncode))
                bad += 1
            checked += 1

    #
    # two formatters that allocate blocks in a different order produce
    # two perfectly good filesystems. demanding identical bytes would be
    # demanding identical decisions, which is the mistake this project
    # has avoided since readext4.py was written.
    #
    # so both images are handed to that reader, written from the
    # on-disk layout, separately from either formatter, and both have
    # to come back clean. clean is not complete: a formatter that left
    # half the tree out writes a clean filesystem of the half it kept.
    # so the files each image holds, as the reader lists them, have to
    # be the same files as well, on a tree shaped to lose that half as
    # well as on the fixtures
    deep = deep_tree(work)
    ours = os.path.join(ROOT, "bin", "tests", "mkext4")
    for tree in (os.path.join(ROOT, "bin", "tests", "ext4root"), deep):
        if not os.path.exists(ours) or not os.path.isdir(tree):
            continue
        trees = {}
        for who, cmd in (("python", ["python3", "tools/mkext4.py"]),
                         ("ours", [ours])):
            img = os.path.join(work, "%s.ext4" % who)
            r = run(cmd + [img, tree, "16"])
            if r.returncode != 0:
                print("  mkext4 (%s) would not build an image: %s"
                      % (who, r.stderr.decode(errors="replace").strip()[:160]))
                bad += 1
                continue
            r = run(["python3", "tools/readext4.py", img])
            if r.returncode != 0 or b"nothing wrong with it" not in r.stdout:
                print("  readext4 refuses the %s image: %s"
                      % (who, (r.stdout + r.stderr).decode(
                          errors="replace").strip()[:200]))
                bad += 1
                continue
            r = run(["python3", "tools/readext4.py", img, "--tree"])
            trees[who] = [line for line in r.stdout.decode().splitlines()
                          if line.startswith("  ")]
            checked += 1
        if len(trees) == 2 and trees["python"] != trees["ours"]:
            print("  mkext4: the two images of %s do not hold the same "
                  "files" % os.path.basename(tree))
            bad += 1

    #
    # the same argument as mkext4, with a second question on top of it.
    # this is the tool whose image the fat32 suite runs against, so it
    # is not enough that both images are good filesystems: they have to
    # be the same filesystem. two formatters that lay the clusters out
    # differently are both right; two that disagree about what a file is
    # *called* are not, and that is exactly what this swap risks, the
    # python wrote its own long-name entries and the C one goes through
    # fat32.c, which learned to write them for this version.
    #
    # so both are handed to tools/readfat.py, written apart from either,
    # and the trees it reads back out have to match line for line.
    ours = os.path.join(ROOT, "bin", "tests", "mkfat")
    for tree in (os.path.join(ROOT, "base/diskroot"), deep):
        if not os.path.exists(ours) or not os.path.isdir(tree):
            continue
        trees = {}
        for who, cmd in (("python", ["python3", "tools/mkfat.py"]),
                         ("ours", [ours])):
            img = os.path.join(work, "%s.fat32" % who)
            r = run(cmd + [img, tree, "64"])
            if r.returncode != 0:
                print("  mkfat (%s) would not build an image: %s"
                      % (who, r.stderr.decode(errors="replace").strip()[:160]))
                bad += 1
                continue
            # --fresh: a formatter is the one thing with no excuse for
            # leaving the free count wrong, since nothing has written to
            # the disk since it made it
            r = run(["python3", "tools/readfat.py", img, "--fresh", "--tree"])
            if r.returncode != 0 or b"nothing wrong with it" not in r.stdout:
                print("  readfat refuses the %s image: %s"
                      % (who, (r.stdout + r.stderr).decode(
                          errors="replace").strip()[:300]))
                bad += 1
                continue
            trees[who] = [line for line in r.stdout.decode().splitlines()
                          if line.startswith("  ")]
            checked += 1

        if len(trees) == 2:
            if trees["python"] != trees["ours"]:
                print("  mkfat: the two images do not hold the same tree")
                t, m = trees["python"], trees["ours"]
                for i in range(max(len(t), len(m))):
                    a = t[i] if i < len(t) else "(nothing)"
                    b = m[i] if i < len(m) else "(nothing)"
                    if a != b:
                        print("      python: %s" % a.strip())
                        print("      ours:   %s" % b.strip())
                        break
                bad += 1
            elif not trees["ours"]:
                print("  mkfat: both images are empty, which checks nothing")
                bad += 1
            checked += 1

    if not bad:
        print("  %d outputs identical to the python tools" % checked)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
