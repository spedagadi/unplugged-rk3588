#!/usr/bin/env python3
"""Add mem=4G cma=1G to the SD bootargs inside dtbo.img.

The strings live in a flattened device tree, so a longer bootargs means a
structural edit. Rather than re-encoding the FDT, this performs a SAME-LENGTH
token swap inside the SD overlay's bootargs only:

    "cgroup_memory=1 "   (16 bytes, deprecated cgroup v1 arg)
    "cma=1G   mem=4G "   (16 bytes; the extra spaces are the padding that keeps
                          the length identical — bootargs tolerate them)

512M was not enough: with a 4K DV FEL film the decoder pool plus the two
scanout buffers commit the whole CMA pool and leave 0-9 MB of slack, so the
next allocation can fail. The image is a desktopless build on a 4 GB board, so
1 GB of contiguous memory is affordable.

The eMMC overlay's string is untouched, and if cma= is already present the
file is left alone, so the stage is idempotent. Fails loudly if the expected
token is not found exactly once.
"""
import sys

SD = b"root=/dev/mmcblk0p8"
OLD = b"cgroup_memory=1 "
NEW = b"cma=1G   mem=4G "


def main(path):
    data = bytearray(open(path, "rb").read())
    if b"cma=1G" in data:
        print("dtbo: already carries cma=1G")
        return 0
    at = data.find(SD)
    if at < 0:
        sys.exit("dtbo: SD bootargs not found")
    end = data.find(b"\x00", at)
    if end < 0:
        sys.exit("dtbo: unterminated SD bootargs")
    string = bytes(data[at:end])
    if string.count(OLD) != 1:
        sys.exit("dtbo: 'cgroup_memory=1 ' occurs %d times, expected 1"
                 % string.count(OLD))
    if string.count(b"cma=") or string.count(b"mem="):
        sys.exit("dtbo: SD bootargs already set memory parameters")
    rel = at + string.find(OLD)
    if len(NEW) != len(OLD):
        sys.exit("dtbo: replacement changes the string length")
    data[rel:rel + len(OLD)] = NEW
    assert len(data) == len(open(path, "rb").read())
    open(path, "wb").write(data)
    # Read back and prove it.
    check = open(path, "rb").read()
    s = check.find(SD)
    e = check.find(b"\x00", s)
    line = check[s:e]
    if b"cma=1G" not in line or b"mem=4G" not in line:
        sys.exit("dtbo: verification failed")
    print("dtbo: SD bootargs now:", line.decode("ascii", "replace"))
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: patch-dtbo.py <dtbo.img>")
    sys.exit(main(sys.argv[1]))