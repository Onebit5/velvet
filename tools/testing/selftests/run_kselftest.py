#!/usr/bin/env python3
"""start the kernel and run every selftest on it. each test prints TAP,
and this prints one TAP stream of the results, with each test's own
output under it as # lines.

qemu starts the kernel itself, with no loader, and hands it the archive
as its initramfs. the archive's /init asks which tests to run, and is
told once, with all of them on one line. it runs each as a program, as
guest, the account with the least the kernel will do for it, in front
of the console, and says on the serial port when each starts and how it
ended. a promise the kernel keeps to a guest it keeps to everybody.
after the last it powers the machine off.

a test that never comes back is killed by /init after --timeout seconds,
or after the timeout= its directory's settings file gives the tests in
it, and the rest still run. a test that takes the kernel down ends the run,
because there is no kernel left to run the rest on. the whole serial log
is kept in bin/<kernel>-kselftest.log either way.

a --disk is the machine's one drive. it gets a copy of it, made fresh
for each run, so what a test writes is gone afterwards and every run
starts from the same disk.

the machine going down is checked too, as results after the tests'
own: that it powered itself off, with the kernel saying so and without
a panic, and then, from here, that every ext4 filesystem on the copy of
the disk was unmounted with no orphans left, by its superblock, and is
clean by the --fsck checker and by readext4.py, and that every fat32
one says it was put away and is clean by readfat.py, none of which
shares a line with the driver. a mount, a journal or an unmount that
left anything behind shows there and nowhere else.

  usage: run_kselftest.py [--timeout SECONDS] [--disk DISK] [--fsck FSCK]
                          KERNEL ARCHIVE TEST...

a TEST is its path under tools/testing/selftests without the .c, which
is also where it is in the archive, under selftests/.
"""

import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time

QUESTION = re.compile(rb"run which selftests\? ")
NOT_THERE = re.compile(rb"init: there is no selftests/(\S+)")
PANIC = re.compile(rb"KERNEL PANIC")
# what the kernel says last on the way to a power off, and a reset never
# gets to. qemu ends the same way for both, since it runs with -no-reboot
GOODBYE = re.compile(rb"The Velvet Room fades")
DOWN_S = 60
TAP = re.compile(r"^(TAP version \d+|\d+\.\.\d+|(not )?ok \d+.*|#( .*)?)$")
READEXT4 = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                        "..", "..", "readext4.py")
READFAT = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                       "..", "..", "readfat.py")
SECTOR = 512
# the superblock is 1024 bytes into the filesystem, its magic 56 into
# that and its incompatible features 96
EXT4_MAGIC_AT = 1024 + 56
EXT4_INCOMPAT_AT = 1024 + 96
# and the newest of the files with no name that something held, which
# a shutdown frees every one of, so after one the list is empty
EXT4_LAST_ORPHAN_AT = 1024 + 232
EXT4_MAGIC = b"\x53\xef"
# the incompatible feature that says the journal is to be replayed. a
# mount sets it and an unmount clears it, so a filesystem that powered
# off with it set was never unmounted, however consistent it is
EXT4_RECOVER = 0x4
# where a fat32 boot sector says what it is. readfat.py reads the rest,
# whether the volume was put away among it
FAT_TYPE_AT = 82
FAT32_TYPE = b"FAT32   "
# what is worth repeating from a panic: what happened and where
PANIC_LINES = re.compile(r"cpu exception|page fault at|double fault|"
                         r"KERNEL PANIC|^in thread")


class Machine:
    """qemu with the serial port on a pipe, and what it has said so far."""

    def __init__(self, kernel, archive, log, disk=None):
        cmd = ["qemu-system-x86_64", "-M", "q35", "-m", "1G",
               "-smp", os.environ.get("CPUS", "2"),
               "-kernel", kernel, "-initrd", archive,
               "-netdev", "user,id=n0", "-device", "e1000,netdev=n0",
               "-display", "none", "-serial", "stdio", "-no-reboot"]
        if disk:
            cmd += ["-drive", "id=data,file=%s,format=raw,if=none" % disk,
                    "-device", "ide-hd,drive=data,bus=ide.0"]
        self.out = bytearray()
        self.lock = threading.Lock()
        self.log = open(log, "wb")
        self.qemu = subprocess.Popen(cmd, stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE,
                                     stderr=subprocess.STDOUT)
        self.listener = threading.Thread(target=self.listen, daemon=True)
        self.listener.start()

    def listen(self):
        while True:
            chunk = os.read(self.qemu.stdout.fileno(), 4096)
            if not chunk:
                return
            with self.lock:
                self.out += chunk
            self.log.write(chunk)
            self.log.flush()

    def mark(self):
        with self.lock:
            return len(self.out)

    def since(self, at):
        with self.lock:
            return bytes(self.out[at:])

    def type(self, text):
        """a line, a few keys at a time: the kernel keeps 256 keys for a
        reader, and a long line sent at once can outrun one"""
        keys = text.encode() + b"\r"
        for at in range(0, len(keys), 32):
            self.qemu.stdin.write(keys[at:at + 32])
            self.qemu.stdin.flush()
            time.sleep(0.05)

    def expect(self, pattern, at, seconds):
        """wait for pattern after `at`. returns where it ended, or None on
        a timeout, or "panic" when the kernel went down first."""
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            seen = self.since(at)
            m = pattern.search(seen)
            if m:
                return at + m.end()
            if PANIC.search(seen):
                return "panic"
            if self.qemu.poll() is not None:
                return None
            time.sleep(0.1)
        return None

    def went_down(self, at):
        """why the machine did not power itself off after `at`, or ""
        when it did"""
        deadline = time.monotonic() + DOWN_S
        while (self.qemu.poll() is None and time.monotonic() < deadline
               and not PANIC.search(self.since(at))):
            time.sleep(0.1)
        if self.qemu.poll() is not None:
            self.listener.join(5)
        seen = self.since(at)
        if PANIC.search(seen):
            return "the kernel panicked on the way down"
        if self.qemu.poll() is None:
            return "it was still up %d seconds after the last test" % DOWN_S
        if not GOODBYE.search(seen):
            return "it went down without the kernel saying so"
        return ""

    def stop(self):
        self.qemu.kill()
        self.qemu.wait()
        self.log.close()


def lines(raw):
    text = raw.decode("utf-8", "replace").replace("\r", "")
    return [l.rstrip() for l in text.split("\n")]


def partitions(disk):
    """every partition the disk's table names, as (number, first byte,
    bytes), out of an mbr or the gpt a protective one stands for"""
    with open(disk, "rb") as f:
        mbr = f.read(2 * SECTOR)
        if len(mbr) < 2 * SECTOR or mbr[510:512] != b"\x55\xaa":
            return []
        entries = [struct.unpack_from("<4xB3xII", mbr, 446 + n * 16)
                   for n in range(4)]
        if all(kind != 0xEE for kind, _, _ in entries):
            return [(n + 1, first * SECTOR, count * SECTOR)
                    for n, (kind, first, count) in enumerate(entries)
                    if kind != 0 and count != 0]
        if mbr[SECTOR:SECTOR + 8] != b"EFI PART":
            return []
        lba, count, size = struct.unpack_from("<QII", mbr, SECTOR + 72)
        f.seek(lba * SECTOR)
        table = f.read(count * size)
    out = []
    for n in range(count):
        e = table[n * size:(n + 1) * size]
        if len(e) < 48 or e[:16] == bytes(16):
            continue
        first, last = struct.unpack_from("<QQ", e, 32)
        out.append((n + 1, first * SECTOR, (last - first + 1) * SECTOR))
    return out


def filesystems(disk):
    """the partitions of the disk that hold ext4 or fat32, as (number,
    first byte, bytes, which)"""
    out = []
    with open(disk, "rb") as f:
        for part in partitions(disk):
            f.seek(part[1] + EXT4_MAGIC_AT)
            if f.read(2) == EXT4_MAGIC:
                out.append(part + ("ext4",))
            f.seek(part[1] + FAT_TYPE_AT)
            if f.read(len(FAT32_TYPE)) == FAT32_TYPE:
                out.append(part + ("fat32",))
    return out


def unclean(disk, first, size, kind, checker):
    """what is wrong with the filesystem at `first`, unmounted and read
    by the checkers, or "" when nothing is"""
    part = os.path.join(os.path.dirname(disk), "part.img")
    with open(disk, "rb") as f, open(part, "wb") as out:
        f.seek(first)
        out.write(f.read(size))
        f.seek(first + EXT4_INCOMPAT_AT)
        incompat, = struct.unpack("<I", f.read(4))
        f.seek(first + EXT4_LAST_ORPHAN_AT)
        orphan, = struct.unpack("<I", f.read(4))
    said = ""
    checkers = ([checker, "-n", part], [sys.executable, READEXT4, part])
    if kind == "fat32":
        checkers = ([sys.executable, READFAT, part],)
    elif incompat & EXT4_RECOVER:
        said = ("its superblock still asks for the journal to be replayed: "
                "it was never unmounted")
    elif orphan != 0:
        said = ("its superblock still lists a file with no name, inode %d: "
                "the shutdown left it held" % orphan)
    for cmd in checkers:
        if said:
            break
        r = subprocess.run(cmd, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True)
        if r.returncode != 0:
            said = r.stdout or "%s exited with %d" % (cmd[0], r.returncode)
    os.remove(part)
    return said


def timeouts(tests, default):
    """each test's timeout: the one the runner was given, or the longer
    timeout= of the settings file in its directory, for the tests that
    take longer than most"""
    out = []
    here = os.path.dirname(os.path.abspath(__file__))
    for test in tests:
        seconds = default
        path = os.path.join(here, os.path.dirname(test), "settings")
        if os.path.exists(path):
            for line in open(path):
                m = re.match(r"^timeout=(\d+)\s*$", line)
                if m:
                    seconds = max(default, int(m.group(1)))
        out.append(seconds)
    return out


def answer(tests, seconds):
    """what /init is told: each run of tests with one timeout, after it"""
    words = []
    said = None
    for test, limit in zip(tests, seconds):
        if limit != said:
            words.append("timeout=%d" % limit)
            said = limit
        words.append(test)
    return " ".join(words)


def judge(output):
    """pass, or why not, from the TAP the test printed."""
    tap = [l for l in output if TAP.match(l)]
    plan = [l for l in tap if re.match(r"^\d+\.\.\d+$", l)]
    if not plan:
        return tap, "no plan: the test did not get far enough to make one"
    planned = int(plan[0].split("..")[1])
    passed = len([l for l in tap if re.match(r"^ok \d+", l)])
    failed = len([l for l in tap if re.match(r"^not ok \d+", l)])
    if not any(l.startswith("# Totals:") for l in tap):
        return tap, "no totals: the test did not finish"
    if failed or passed != planned:
        return tap, "%d of %d passed" % (passed, planned)
    return tap, ""


def main(argv):
    args = argv[1:]
    timeout = 30
    disk = None
    checker = "bin/tests/fsckext4"
    while len(args) >= 2 and args[0] in ("--timeout", "--disk", "--fsck"):
        if args[0] == "--timeout":
            timeout = int(args[1])
        elif args[0] == "--disk":
            disk = args[1]
        else:
            checker = args[1]
        args = args[2:]
    if len(args) < 2:
        sys.exit("usage: run_kselftest.py [--timeout SECONDS] [--disk DISK] "
                 "[--fsck FSCK] KERNEL ARCHIVE TEST...")
    kernel, archive, tests = args[0], args[1], args[2:]
    if disk and not os.access(checker, os.X_OK):
        sys.exit("no checker at %s for the disk afterwards: make %s, or "
                 "name one with --fsck" % (checker, checker))

    os.makedirs("bin", exist_ok=True)
    log = "bin/%s-kselftest.log" % os.path.basename(kernel)
    scratch = tempfile.mkdtemp(prefix="velvet-kselftest-")
    copy = None
    if disk:
        copy = os.path.join(scratch, "disk.img")
        shutil.copyfile(disk, copy)
    try:
        return run(kernel, archive, tests, timeout, log, copy, checker)
    finally:
        shutil.rmtree(scratch)


def run(kernel, archive, tests, timeout, log, disk, checker):
    parts = filesystems(disk) if disk else []
    print("TAP version 13")
    print("1..%d" % (len(tests) + 1 + len(parts) if tests else 0))
    print("# timeout set to %d" % timeout)
    if not tests:
        print("# Totals: pass:0 fail:0")
        return 0

    limits = timeouts(tests, timeout)
    for test, limit in zip(tests, limits):
        if limit != timeout:
            print("# %s: timeout set to %d by its settings" % (test, limit))
    m = Machine(kernel, archive, log, disk)
    at = m.expect(QUESTION, 0, 120)
    gone = None
    if isinstance(at, int):
        m.type(answer(tests, limits))
    elif at == "panic":
        gone = "the kernel panicked before /init asked"
    else:
        gone = "the machine never got to /init's question"

    passed = failed = 0
    for n, (test, limit) in enumerate(zip(tests, limits), 1):
        name = "selftests: %s" % test.replace("/", ": ")
        print("# %s" % name)
        if gone:
            print("not ok %d %s # not run: %s" % (n, name, gone))
            failed += 1
            continue

        mark = re.escape(test.encode())
        start = m.expect(re.compile(rb"init: selftests/" + mark +
                                    rb" starts\r?\n"), at, 30)
        if not isinstance(start, int):
            missing = NOT_THERE.search(m.since(at))
            gone = ("the archive has no selftests/%s"
                    % missing.group(1).decode()
                    if missing else "/init never started %s" % test)
            print("not ok %d %s # not run: %s" % (n, name, gone))
            failed += 1
            continue

        ended = re.compile(rb"init: selftests/" + mark +
                           rb" (?:ended with (-?\d+)|ended by signal (\d+)"
                           rb"|ran out of)")
        # /init kills a test at the timeout; this is for an /init that
        # never says so
        end = m.expect(ended, start, limit + 15)
        if end == "panic":
            time.sleep(1)       # the rest of the panic, for the record
            output = lines(m.since(start))
            tap, why = judge(output)
            for l in tap:
                print("# " + l)
            for l in output:
                if PANIC_LINES.search(l):
                    print("# " + l)
            gone = "the kernel panicked during %s" % test
            print("not ok %d %s # kernel panic" % (n, name))
            failed += 1
            continue
        if end is None:
            for l in judge(lines(m.since(start)))[0]:
                print("# " + l)
            gone = "%s never came back" % test
            print("not ok %d %s # not run: /init never said how %s ended"
                  % (n, name, test))
            failed += 1
            continue

        told = ended.search(m.since(start))
        output = lines(m.since(start)[:told.start()])
        tap, why = judge(output)
        for l in tap:
            print("# " + l)
        at = end
        if told.group(2) is not None:
            print("not ok %d %s # %s" % (n, name, why or "ended by signal %s"
                                         % told.group(2).decode()))
            failed += 1
        elif told.group(1) is None:
            print("not ok %d %s # TIMEOUT %d seconds" % (n, name, limit))
            failed += 1
        elif why or told.group(1) != b"0":
            print("not ok %d %s # %s" % (n, name, why or "exited with %s"
                                         % told.group(1).decode()))
            failed += 1
        else:
            print("ok %d %s" % (n, name))
            passed += 1

    # /init powers the machine off after the last, which ends qemu. a
    # machine that went down any other way, or not at all, has left its
    # disk as a power cut would, and a checker has nothing to say about
    # that worth hearing
    n = len(tests) + 1
    name = "shutdown: the machine powered itself off"
    down = m.went_down(at) if not gone else None
    if down and PANIC.search(m.since(at)):
        time.sleep(1)           # the rest of the panic, for the record
        for l in lines(m.since(at)):
            if PANIC_LINES.search(l):
                print("# " + l)
    m.stop()
    if gone:
        print("not ok %d %s # not run: %s" % (n, name, gone))
        failed += 1
    elif down:
        print("not ok %d %s # %s" % (n, name, down))
        failed += 1
    else:
        print("ok %d %s" % (n, name))
        passed += 1
    for number, first, size, kind in parts:
        n += 1
        name = ("shutdown: partition %d of the disk is clean afterwards"
                % number)
        if gone or down:
            print("not ok %d %s # not run: the machine did not power "
                  "itself off" % (n, name))
            failed += 1
            continue
        said = unclean(disk, first, size, kind, checker)
        for l in said.splitlines():
            print("# " + l)
        if said:
            print("not ok %d %s" % (n, name))
            failed += 1
        else:
            print("ok %d %s" % (n, name))
            passed += 1

    print("# Totals: pass:%d fail:%d" % (passed, failed))
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
