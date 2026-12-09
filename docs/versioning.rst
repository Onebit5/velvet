releases
========

velvet does not put version numbers in commits. the log is a record of
changes, not a sequence of numbered drops: a commit says what it changed and
why, and nothing about which release it will end up in. the numbers live in
**github releases**, and a release is cut from ``master`` when a milestone is
done.

how a release happens
---------------------

#. the work for a roadmap entry is merged, in pull requests with their
   tests, and CI is green on ``master``.
#. a last pull request, the release's, bumps ``VERSION``, ``PATCHLEVEL``
   and ``SUBLEVEL`` at the top of the ``GNUmakefile`` to the new number
   and takes the entry off the roadmap.
#. when it is merged and CI is green on ``master``, the tag ``vX.Y.Z``
   goes on its merge commit, which is ``master``'s tip, and not on the
   release commit under it. the merge commit is what ``master`` was when
   the release was cut and what CI ran on there, and ``git describe`` on
   it says ``vX.Y.Z`` and nothing after it.
#. the release is published on github from that tag, and it is named
   exactly as the tag is, ``vX.Y.Z``. its notes are a few lines saying
   what the version is about and every pull request it was made of. what
   changed and why is in those, and in their commits.

the tag and the release are the version. no commit in the history names
it but the two the release's pull request brings, the release commit and
its merge.

a system built on this kernel names the release it builds on by its
version alone, and clones whatever the tag is. so **a tag here is never
moved once it is pushed**: a tag that moved would hand every build after
it a different kernel under the same name. a fix to a release is the next
release.

the number is this kernel's own. a system built on it has a number of its
own, and moves to a new release of this one when it is ready.

the 0.x milestones
------------------

until 1.0.0 the rule that makes a number worth anything is simple:

    every version is a machine that boots.

a version that only builds, or only passes its tests, is not a version. the
number is a claim about a disk, and the claim is checked the same way
everything else is, in CI, which boots it to run the selftests and fails
when it does not come up. that is why there are eighty-odd
of them instead of five, and why a release is cut only when the machine it
names has been watched to start.

it has a second edge worth saying plainly: because each version boots, a
regression can be bisected to the release that owns it. the `testing`_ page
describes the checks; the releases say which version, and which pull request
of it, brought the thing that broke.

after 1.0.0
-----------

once the project reaches 1.0.0 the milestone rule stops. from there the
numbers are ordinary versions, bumped when they grow unwieldy rather than
because a machine learned something, and a number no longer carries the
sentence a 0.x number carried. the releases keep happening; the ceremony
does not.

where a version lives
---------------------

``ROADMAP.md <../ROADMAP.md>``
   the plan. one entry per version, each entry the sentence that version is
   about. everything after 0.4.x is written there too, so the shape of the
   project is public before the work is done. the roadmap also names the
   non-goals, and those are as much a part of the plan as the goals.

the releases on github
   the record, newest first, one per version: what it is about, and the
   pull requests it was made of, which say what changed and why, and whose
   commits say how. up to 0.4.10 the record was a changelog kept in the
   tree, and it is still there at its last tag,
   ``git show v0.4.10:CHANGELOG.md``, saying where the history before 0.4.0
   is kept.

the top of the ``GNUmakefile``
   the one place the version is written down, as ``VERSION``,
   ``PATCHLEVEL`` and ``SUBLEVEL``. the build turns them into
   ``<generated/version.h>``, and the boot banner and ``/proc/version``
   both print that one macro, so they can never disagree about which
   kernel they are running. ``make
   kernelrelease`` prints it. it is the kernel's number and nobody else's:
   a system built on it has its own.

all three have to agree at the moment a release is cut. a version in one and
not the others is the kind of inconsistency that looks fine until a machine
is asked what it is.

a release that turns out to be wrong is not edited and re-tagged. the next
one fixes it, and its notes say so, because release notes that get quietly
corrected are notes nobody can trust about the past.

.. _testing: testing.rst
