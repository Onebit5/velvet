#!/usr/bin/env python3
"""busybox's testsuite on the build machine, for the machine to be held to.

the suite runs in a chroot of the tree busybox was installed into, the
one the selftest disk takes it from, so on both sides it sees the same
files, and with the same environment as busybox/testsuite gives it on
the machine: PATH and HOME and nothing else. the chroot is made in a
user namespace, as root of it, which is what lets the build machine
make one without being root of anything else, and which is root to the
suite the way the machine's root is. /dev and /proc are the build
machine's, bound in.

what it writes is the suite's results, one to a line as it says them,
PASS: or FAIL: or SKIPPED: or UNTESTED: and the test's name, in the
order it ran them. a machine that allows no user namespace to anyone
but root is said to be one, and nothing is written.

  host.py ROOT OUT
"""

import os
import re
import shutil
import subprocess
import sys

RESULT = re.compile(r"^(PASS|FAIL|SKIPPED|UNTESTED): ")

# the environment busybox/testsuite.c runs the suite with, word for word
RUN = ("exec /usr/bin/env -i PATH=/bin:/sbin:/usr/bin:/usr/sbin HOME=/ "
       "/bin/sh -c 'cd /usr/lib/busybox/testsuite && exec ./runtest'")

INSIDE = ('mount --rbind /dev "$1/dev" && mount --rbind /proc "$1/proc" '
          '&& exec chroot "$1" /bin/sh -c "$2"')


def die(msg):
    print("host.py: " + msg, file=sys.stderr)
    sys.exit(1)


def main(argv):
    if len(argv) != 3:
        die("usage: host.py ROOT OUT")
    root, out = argv[1:]
    if not os.path.exists(os.path.join(root, "usr", "lib", "busybox",
                                       "testsuite", "runtest")):
        die("%s has no busybox testsuite in usr/lib/busybox" % root)

    # a copy, since the suite writes beside itself, with somewhere for
    # /dev, /proc and /tmp to be
    tree = os.path.abspath(out + ".root")
    shutil.rmtree(tree, ignore_errors=True)
    shutil.copytree(root, tree, symlinks=True)
    for name in ("dev", "proc", "tmp"):
        os.makedirs(os.path.join(tree, name), exist_ok=True)
    os.chmod(os.path.join(tree, "tmp"), 0o1777)

    r = subprocess.run(["unshare", "--user", "--map-root-user", "--mount",
                        "sh", "-c", INSIDE, "sh", tree, RUN],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       text=True, errors="replace")
    lines = [l for l in r.stdout.splitlines() if RESULT.match(l)]

    # the binds went with the namespace. were they here still, the copy
    # would be the build machine's /dev to remove, so it is not touched
    for name in ("dev", "proc"):
        if os.listdir(os.path.join(tree, name)):
            die("%s/%s is not empty after the run, and is left as it is"
                % (tree, name))
    shutil.rmtree(tree, ignore_errors=True)
    if not lines:
        tail = "\n    ".join(r.stdout.splitlines()[-8:])
        die("busybox's testsuite did not run in a chroot here, which needs "
            "a user namespace this machine may not allow (on ubuntu, "
            "kernel.apparmor_restrict_unprivileged_userns=0):\n    " + tail)
    with open(out, "w") as f:
        f.write("\n".join(lines) + "\n")
    print("  busybox's testsuite here: %d passed, %d failed"
          % (sum(1 for l in lines if l.startswith("PASS")),
             sum(1 for l in lines if l.startswith("FAIL"))), file=sys.stderr)


if __name__ == "__main__":
    main(sys.argv)
