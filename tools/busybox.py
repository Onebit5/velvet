#!/usr/bin/env python3
"""busybox, the programs the selftests hold the kernel to: fetch it,
check it, build it and install it.

tools/testing/selftests/busybox/release.mk names one release by its
version and the sha256 of its tarball. the tarball is fetched into the
directory this is given, which the makefile keeps as obj/busybox/,
unless it is there already with that sum, and one without the sum is
refused rather than built. a fetch that fails, or brings anything but
that sum, is tried again a little later, a few times, since a server
that does not answer for a minute is no reason for a build to fail.
then the release is built the way busybox is built for any linux
machine, from its own defconfig and with its source untouched, but for
what this machine needs of it:

  CONFIG_STATIC         one file, which runs with nothing beside it
  CONFIG_EXTRA_CFLAGS   built for the cpu every program for the machine
                        is built for, against the build machine's linux
                        headers and none of its libc's, since musl has
                        a libc's headers and no kernel's
  CONFIG_TC off         tc needs the cbq scheduler's definitions, which
                        linux's headers stopped carrying in 6.8

and it is installed, the busybox binary and a link for every one of its
programs, as `make install` lays them out, into the directory given,
and beside them, in usr/lib/busybox/, busybox's own testsuite, laid out
the way its runner looks for it: the testsuite in testsuite/, and one
directory up from it the busybox it tests and the configuration it was
built with, which the testsuite reads to know what to test.

  busybox.py OBJDIR OUTDIR CC HOSTCC CFLAGS [URL]
"""

import hashlib
import os
import re
import shutil
import subprocess
import sys
import tarfile
import time
import urllib.request

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
PIN = os.path.join(ROOT, "tools", "testing", "selftests", "busybox",
                   "release.mk")

# the kernel's headers busybox includes, beside linux/ where they are
HEADERS = ("linux", "asm-generic", "mtd", "scsi", "sound", "video", "misc")

# how many times the tarball is asked for, and the wait before the
# second, which grows by as much again before each one after it
TRIES = 4
WAIT = 15


def say(msg):
    print("  " + msg, file=sys.stderr)


def die(msg):
    print("busybox.py: " + msg, file=sys.stderr)
    sys.exit(1)


def pinned():
    values = {}
    for line in open(PIN):
        m = re.match(r"^(BUSYBOX_[A-Z0-9]+)\s*[?:]?=\s*(\S+)", line)
        if m:
            values[m.group(1)] = m.group(2)
    return values


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def fetch(objdir, url, version, want):
    """the tarball, in objdir, with the sum the pin says it has."""
    name = "busybox-%s.tar.bz2" % version
    path = os.path.join(objdir, name)
    if os.path.exists(path) and sha256(path) == want:
        return path
    src = "%s/%s" % (url, name)
    part = path + ".part"
    for n in range(1, TRIES + 1):
        say("fetching " + src)
        try:
            with urllib.request.urlopen(src, timeout=120) as r, \
                    open(part, "wb") as f:
                shutil.copyfileobj(r, f)
            got = sha256(part)
            if got == want:
                os.replace(part, path)
                return path
            why = "%s has sha256 %s, and release.mk says %s" % (name, got,
                                                               want)
        except OSError as e:
            why = "could not fetch %s: %s" % (src, e)
        if n < TRIES:
            say("%s; again in %d s" % (why, WAIT * n))
            time.sleep(WAIT * n)
    if os.path.exists(part):
        os.remove(part)
    die("%s, %d times" % (why, TRIES))


def kernel_headers(hostcc, dest):
    """the build machine's linux headers, copied into dest on their own,
    so the build sees them and not the libc headers they are kept with"""
    probe = "#include <linux/limits.h>\n#include <asm/types.h>\n"
    r = subprocess.run([hostcc, "-E", "-H", "-x", "c", "-"], input=probe,
                       capture_output=True, text=True)
    found = dict((os.path.basename(os.path.dirname(p)), os.path.dirname(p))
                 for p in re.findall(r"^\.+ (\S+)$", r.stderr, re.M))
    if "linux" not in found or "asm" not in found:
        die("%s finds no linux headers: install the kernel's headers "
            "(linux-libc-dev, kernel-headers)" % hostcc)
    shutil.rmtree(dest, ignore_errors=True)
    os.makedirs(dest)
    above = os.path.dirname(found["linux"])
    for name in HEADERS:
        if os.path.isdir(os.path.join(above, name)):
            shutil.copytree(os.path.join(above, name),
                            os.path.join(dest, name))
    shutil.copytree(found["asm"], os.path.join(dest, "asm"))


def busybox_make(src, log, *args, stdin=None):
    """busybox's own make, with none of this tree's make variables in its
    environment, since busybox's makefile reads some of the same names"""
    ours = ("MAKEFLAGS", "MFLAGS", "MAKELEVEL", "MAKEOVERRIDES")
    env = dict((k, v) for k, v in os.environ.items() if k not in ours)
    given = {"input": stdin} if stdin else {"stdin": subprocess.DEVNULL}
    with open(log, "a") as out:
        r = subprocess.run(["make", "-C", src] + list(args), env=env,
                           stdout=out, stderr=subprocess.STDOUT, text=True,
                           **given)
    if r.returncode != 0:
        tail = open(log).read().splitlines()[-20:]
        die("make %s failed:\n    %s" % (" ".join(args), "\n    ".join(tail)))


def configure(src, include, cflags):
    path = os.path.join(src, ".config")
    text = open(path).read()
    want = {
        "CONFIG_STATIC": "y",
        "CONFIG_EXTRA_CFLAGS": '"%s -idirafter %s"' % (cflags, include),
        "CONFIG_TC": None,
    }
    for key, value in want.items():
        line = ("%s=%s" % (key, value)) if value else ("# %s is not set" % key)
        text, n = re.subn(r"^(# )?%s(=.*| is not set)$" % key, line, text,
                          flags=re.M)
        if n != 1:
            die("defconfig has no %s to set" % key)
    open(path, "w").write(text)


def main(argv):
    if len(argv) not in (6, 7):
        die("usage: busybox.py OBJDIR OUTDIR CC HOSTCC CFLAGS [URL]")
    objdir, outdir, cc, hostcc, cflags = argv[1:6]
    pin = pinned()
    url = argv[6] if len(argv) == 7 and argv[6] else pin["BUSYBOX_URL"]
    version = pin["BUSYBOX_VERSION"]

    os.makedirs(objdir, exist_ok=True)
    objdir = os.path.abspath(objdir)
    tarball = fetch(objdir, url, version, pin["BUSYBOX_SHA256"])

    # a fresh copy of the release for every build, so what is built is
    # the release and nothing a build before it left behind
    src = os.path.join(objdir, "busybox-%s" % version)
    shutil.rmtree(src, ignore_errors=True)
    with tarfile.open(tarball) as t:
        t.extractall(objdir, filter="data")
    include = os.path.join(objdir, "include")
    kernel_headers(hostcc, include)

    log = os.path.join(objdir, "build.log")
    open(log, "w").close()
    tools = ["CC=" + cc, "HOSTCC=" + hostcc]
    say("building busybox %s" % version)
    busybox_make(src, log, *tools, "defconfig")
    configure(src, include, cflags)
    busybox_make(src, log, *tools, "oldconfig", stdin="\n" * 1000)
    busybox_make(src, log, *tools, "-j%d" % (os.cpu_count() or 1))

    shutil.rmtree(outdir, ignore_errors=True)
    busybox_make(src, log, *tools, "CONFIG_PREFIX=" + os.path.abspath(outdir),
                 "install")
    if not os.path.exists(os.path.join(outdir, "bin", "busybox")):
        die("make install left no bin/busybox in %s" % outdir)

    suite = os.path.join(outdir, "usr", "lib", "busybox")
    os.makedirs(suite)
    shutil.copytree(os.path.join(src, "testsuite"),
                    os.path.join(suite, "testsuite"), symlinks=True)
    shutil.copy(os.path.join(src, ".config"), os.path.join(suite, ".config"))
    os.symlink("/bin/busybox", os.path.join(suite, "busybox"))


if __name__ == "__main__":
    main(sys.argv)
