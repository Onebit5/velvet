---
name: bug report
about: something the machine gets wrong
title: ''
labels: bug
assignees: ''
---

<!-- one bug per issue, please. if you have found two, open two.

     this is the kernel's tracker. a bug in a program, a libc or a
     toolchain belongs to the system that ships it; if you cannot tell which
     side it is on, open it here and say so. -->

## what happens

<!-- what the machine did, and what it should have done instead. -->

## how to reproduce

<!-- the smallest sequence that shows it: exact commands, in order. -->

```sh
make kselftest TARGETS=...
# or the qemu line from docs/dev-tools/kselftest.rst, and then, at /init:
```

## where it lives

<!-- the subsystem, as best you can tell: arch, boot, mm, sched, fs, drivers,
     net, lib, shell, tools. a guess is fine and saves a round trip. -->

## the machine

- version: the banner prints `velvet v...`, and `make kernelrelease`
  prints the one a checkout would build
- commit: `git rev-parse --short HEAD`, or, if you saw it in a system
  built on velvet, the release that system ships, which the banner prints
- host: `uname -a`, and the versions of gcc and nasm
- seen on this repository's own selftests (`make kselftest` here), or on
  a system built on it, and which one?
- qemu settings, if they are not the defaults. `make kselftest` uses
  `-smp 2 -m 1G` unless `CPUS` says otherwise

## the output

<!-- the serial log, or what is on the screen. bin/velvet-kselftest.log if
     the selftests produced it. if it panicked, the whole panic: the
     backtrace is the useful part, and the registers above it. -->

## does the suite see it?

- [ ] `make kselftest TARGETS=host` fails, a host suite or a checker
- [ ] `make kselftest` fails, a selftest
- [ ] it only happens by hand
