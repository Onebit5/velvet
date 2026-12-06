# busybox, the programs 0.4.11 holds the kernel to: a release, by its
# version and the sha256 its tarball has to have, which is busybox's
# own published sum. the newest release busybox itself calls stable.
# tools/busybox.py fetches it, checks it and builds it, and fetches
# again only when this names another release
BUSYBOX_VERSION := 1.36.1
BUSYBOX_SHA256  := b8cc24c9574d809e7279c3be349795c5d5ceb6fdf19ca709f80cde50e47de314
BUSYBOX_URL     ?= https://busybox.net/downloads
