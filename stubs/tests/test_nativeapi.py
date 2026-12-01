#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare the readings of the built NativeApiMac stand-in with the system's own.

  test_nativeapi.py OUT_DIR WORK_DIR

Loads OUT_DIR/lib/libNativeApiMac.so into this process (ctypes) with WORK_DIR
as the working directory, which stands for the game directory, and compares:

  T5_GetDiskSpaceAvailableBytes, T5_GetDiskSpaceUsedBytes
      with df(1) for "." (df -B1 --output=avail,used), else os.statvfs
  T5_GetSystemMemoryAvailableBytes
      with free(1)'s "available" column (free -b), else /proc/meminfo
  T5_GetAppMemoryResidentBytes
      with ps(1)'s RSS of this process (ps -o rss=), else /proc/self/status
  T5_GetAppMemoryFootprintBytes
      with RssAnon + VmSwap of /proc/self/status

each read before and after the call, with a tolerance for what changes in
between (other programs write to the disk and use memory meanwhile). Then
builds the same source with the three paths pointed into WORK_DIR and checks
the units and the fallback: a value of N kB gives N * 1024 bytes, a missing or
malformed file and a failing statvfs give 0, as the stand-in gave before.
Prints one line per check and "N passed, M failed".
"""

import ctypes
import os
import shutil
import subprocess
import sys
from pathlib import Path

MIB = 1024 * 1024
FUNCTIONS = ["T5_GetDiskSpaceAvailableBytes", "T5_GetDiskSpaceUsedBytes", "T5_GetSystemMemoryAvailableBytes",
             "T5_GetAppMemoryResidentBytes", "T5_GetAppMemoryFootprintBytes", "T5_GetDeviceThermalState"]

passed = failed = 0


def check(ok, what):
    global passed, failed
    print(f"{'PASS' if ok else 'FAIL'}  {what}")
    passed += bool(ok)
    failed += not ok


def load(path):
    library = ctypes.CDLL(str(path), mode=ctypes.RTLD_LOCAL)
    for name in FUNCTIONS:
        getattr(library, name).restype = ctypes.c_int32 if name.endswith("ThermalState") else ctypes.c_int64
        getattr(library, name).argtypes = []
    return library


def status_kib(key):
    for line in Path("/proc/self/status").read_text().splitlines():
        if line.startswith(key + ":"):
            return int(line.split()[1]) * 1024
    return 0


def disk():
    if shutil.which("df"):
        out = subprocess.run(["df", "-B1", "--output=avail,used", "."], capture_output=True, text=True, check=True)
        avail, used = out.stdout.split("\n")[1].split()
        return "df", int(avail), int(used)
    fs = os.statvfs(".")
    return "os.statvfs", fs.f_bavail * fs.f_frsize, (fs.f_blocks - fs.f_bfree) * fs.f_frsize


def memory_available():
    if shutil.which("free"):
        out = subprocess.run(["free", "-b"], capture_output=True, text=True, check=True).stdout.splitlines()
        columns = out[0].split()
        mem = out[1].split()[1:]
        return "free", int(dict(zip(columns, mem))["available"])
    for line in Path("/proc/meminfo").read_text().splitlines():
        if line.startswith("MemAvailable:"):
            return "/proc/meminfo", int(line.split()[1]) * 1024
    return "/proc/meminfo", 0


def resident():
    if shutil.which("ps"):
        out = subprocess.run(["ps", "-o", "rss=", "-p", str(os.getpid())], capture_output=True, text=True, check=True)
        return "ps", int(out.stdout.strip()) * 1024
    return "/proc/self/status", status_kib("VmRSS")


def within(value, before, after, tolerance):
    low, high = min(before, after) - tolerance, max(before, after) + tolerance
    return low <= value <= high


def megabytes(value):
    """What the game makes of it: ConversionUtils.BytesToMegabytes."""
    return int(ctypes.c_float(float(value)).value * ctypes.c_float(1e-06).value)


# NativeAgeSignalCallbacksApple.OnAgeSignals: (long, int x 7), returns nothing.
AGE_SIGNALS = ctypes.CFUNCTYPE(None, ctypes.c_int64, *[ctypes.c_int32] * 7)


def check_age_signals(path):
    """T5_RequestAgeSignals answers at once, inside the call, with the request
    id and outcome 0 (Unsupported) and nothing else (behaviour.toml)."""
    library = ctypes.CDLL(str(path), mode=ctypes.RTLD_LOCAL)
    request = library.T5_RequestAgeSignals
    request.restype = None
    request.argtypes = [ctypes.c_int64, ctypes.c_int32, ctypes.c_int32, ctypes.c_int32, AGE_SIGNALS]
    answers = []
    callback = AGE_SIGNALS(lambda *values: answers.append(values))
    request(7_000_000_001, 13, 16, -1, callback)
    check(answers == [(7_000_000_001, 0, 0, 0, 0, 0, 0, 0)],
          f"T5_RequestAgeSignals answers Unsupported for the request at once ({answers})")


def main():
    out, work = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
    work.mkdir(parents=True, exist_ok=True)
    os.chdir(work)
    api = load(out / "lib" / "libNativeApiMac.so")

    # The disk: 1 % of the file system's size or 256 MiB, whichever is more,
    # for what other programs write meanwhile.
    tool, avail_before, used_before = disk()
    available, used = api.T5_GetDiskSpaceAvailableBytes(), api.T5_GetDiskSpaceUsedBytes()
    _, avail_after, used_after = disk()
    tolerance = max(256 * MIB, (avail_before + used_before) // 100)
    check(available > 0 and within(available, avail_before, avail_after, tolerance),
          f"disk space available: {available} bytes ({megabytes(available)} MB as the game counts), "
          f"{tool} says {avail_before}..{avail_after}")
    check(used > 0 and within(used, used_before, used_after, tolerance),
          f"disk space used: {used} bytes ({megabytes(used)} MB), {tool} says {used_before}..{used_after}")

    # Memory of the system: 5 % or 256 MiB.
    tool, mem_before = memory_available()
    memory = api.T5_GetSystemMemoryAvailableBytes()
    _, mem_after = memory_available()
    check(memory > 0 and within(memory, mem_before, mem_after, max(256 * MIB, mem_before // 20)),
          f"system memory available: {memory} bytes ({megabytes(memory)} MB), {tool} says {mem_before}..{mem_after}")

    # Memory of this process (the library runs in it): 32 MiB.
    tool, rss_before = resident()
    rss = api.T5_GetAppMemoryResidentBytes()
    _, rss_after = resident()
    check(rss > 0 and within(rss, rss_before, rss_after, 32 * MIB),
          f"app memory resident: {rss} bytes ({megabytes(rss)} MB), {tool} says {rss_before}..{rss_after}")
    own_before = status_kib("RssAnon") + status_kib("VmSwap")
    footprint = api.T5_GetAppMemoryFootprintBytes()
    own_after = status_kib("RssAnon") + status_kib("VmSwap")
    check(footprint > 0 and within(footprint, own_before, own_after, 32 * MIB) and footprint <= rss + own_after,
          f"app memory footprint: {footprint} bytes ({megabytes(footprint)} MB), "
          f"RssAnon + VmSwap say {own_before}..{own_after}")
    check(api.T5_GetDeviceThermalState() == 0, "thermal state: 0 (nominal), as before")

    # Units and the fallback, on the same source with its paths in WORK_DIR.
    fake = work / "fallback"
    fake.mkdir(exist_ok=True)
    library = fake / "libNativeApiMac-paths.so"
    compiler = os.environ.get("CC", "cc")
    build = subprocess.run(
        [compiler, "-std=c11", "-D_GNU_SOURCE", "-O1", "-g", "-fPIC", "-shared", "-fvisibility=hidden",
         "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", f"-I{out / 'src'}",
         f'-DTAVERN_DISK_PATH="{fake / "no-such-directory"}"', f'-DTAVERN_MEMINFO="{fake / "meminfo"}"',
         f'-DTAVERN_SELF_STATUS="{fake / "status"}"', "-o", str(library), str(out / "src" / "NativeApiMac.c")],
        capture_output=True, text=True)
    if build.returncode != 0:
        print(build.stdout + build.stderr)
        check(False, "the source builds with its paths changed")
        return 1
    paths = load(library)
    readings = lambda: [paths.T5_GetSystemMemoryAvailableBytes(), paths.T5_GetAppMemoryResidentBytes(),
                        paths.T5_GetAppMemoryFootprintBytes()]
    check([paths.T5_GetDiskSpaceAvailableBytes(), paths.T5_GetDiskSpaceUsedBytes()] == [0, 0],
          "statvfs failing (no such directory): disk figures 0, as before")
    for name in ("meminfo", "status"):
        (fake / name).unlink(missing_ok=True)
    check(readings() == [0, 0, 0], "no /proc files: memory figures 0, as before")
    (fake / "meminfo").write_text("MemTotal:       32303544 kB\nMemFree:         1 kB\nMemAvailable:    21697392 kB\n")
    (fake / "status").write_text("Name:\tgame\nVmRSS:\t  123456 kB\nRssAnon:\t   100000 kB\nVmSwap:\t     2345 kB\n")
    check(readings() == [21697392 * 1024, 123456 * 1024, (100000 + 2345) * 1024],
          "N kB in /proc gives N * 1024 bytes; footprint is RssAnon + VmSwap")
    (fake / "status").write_text("Name:\tgame\nVmRSS:\t  123456 kB\nRssAnon:\t   100000 kB\n")
    check(paths.T5_GetAppMemoryFootprintBytes() == 100000 * 1024, "without a VmSwap line the footprint is RssAnon")
    (fake / "meminfo").write_text("MemAvailable:    lots kB\n")
    (fake / "status").write_text("VmRSS: 12 MB\nRssAnon: -5 kB\n")
    check(readings() == [0, 0, 0], "malformed values (no number, another unit, negative): 0")
    (fake / "meminfo").write_text("MemAvailableX:   5 kB\nXMemAvailable: 6 kB\n")
    check(paths.T5_GetSystemMemoryAvailableBytes() == 0, "only the exact key counts")
    check_age_signals(Path(sys.argv[1]).resolve() / "lib/libNativeApiMac.so")
    print(f"{passed} passed, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
