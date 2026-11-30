#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Decide whether a directory is a script's own work directory, and clean it.

Every script and test program of the repository that deletes or empties a
directory given to it (an option such as --dir, --out or --work, or a
variable such as TAVERN_CHECK_DIR) does it through this module, directly
(Python, or a program that runs it) or through tools/workdir.sh (shell), so
there is one set of rules:

  1. The path is made absolute and its physical path is found: symbolic
     links and '..' resolved (os.path.realpath).
  2. Refused, untouched, with the path and the reason:
       - a symbolic link in place of the directory itself;
       - '/', the home directory ($HOME), the repository, and any directory
         that contains the home directory or the repository;
       - a physical path outside every allowed place (--within), which is
         what a symbolic link among the components or a '..' that leads
         outside comes to; the allowed place itself, unless --allow-root;
       - something that is not a directory;
       - an existing, non-empty directory without the marker file, unless
         one of the three cases of positive evidence below holds.
  3. Accepted: a directory carrying the marker file MARKER (written by this
     module when it created or took over the directory); a missing one
     (created, with the marker); an empty one (taken over, the marker
     written); and, for the directories under build/ that predate the
     marker (never a directory merely for being there):
       - build/<name> where <name> is the default directory of one of the
         repository's scripts (DEFAULTS: build/check of bin/check, build/app
         of tests/app/run, ...), which only those scripts make;
       - a directory directly inside a marked work directory (bin/check's
         build/check-x/build, ...): the marked one may be emptied whole
         anyway;
       - one named by hand, once: `tools/workdir.py adopt --by NAME
         --within DIR PATH` (only under build/).
     Each is marked when it is taken, so the evidence is the marker after.

Only then is anything removed, and only inside the directory accepted: it is
opened (O_NOFOLLOW) when it is accepted and every removal goes through that
handle, one component at a time, never following a symbolic link (a link
inside is removed as a link) and never crossing a mount point (another file
system, or a bind mount of the same one: the device and the mount id of
each directory are compared with its parent's, as /proc/self/fdinfo gives
it). A mount point inside stops the removal with an error; nothing below it
is touched. The marker stays when a directory is emptied.

Command line (tools/workdir.sh wraps it):

  workdir.py claim  --by NAME --within DIR... [--allow-root] [--dry-run] PATH
  workdir.py clean  ...same... PATH            empty it, keep the marker
  workdir.py remove ...same... PATH CHILD...   remove CHILD (relative) in it
  workdir.py delete ...same... PATH            remove it, marker and all
  workdir.py adopt  ...same... PATH            mark a non-empty unmarked
                                               directory under build/ as a
                                               work directory (once, by hand)

claim, clean, remove and adopt print the physical path on success; every
action exits with 2 after printing "NAME: refusing ...: REASON" on a refusal.
--dry-run decides and prints what it would do, and creates, writes and
removes nothing (the way to show the refusals for the real home directory
and the real repository).
"""
import argparse
import os
import stat
import sys
import tempfile
from pathlib import Path

MARKER = ".tavern-workdir"
ROOT = Path(os.path.realpath(Path(__file__).resolve().parent.parent))

# The directories under build/ the repository's scripts use when given no
# other (bin/check, bin/fuzz, bin/install, stubs/build, tests/*/run, the kill
# test): build/<name>. Only these are adopted from before the marker without
# a word from the user.
DEFAULTS = ("app", "check", "fuzz-corpus", "fuzz-crashes", "game", "kill-test", "launch", "locations", "login", "makepkg",
            "stubs", "unity")

DIRECTORY_FLAGS = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC


class Refused(Exception):
    """The directory is not the caller's to clean; the message says why."""


def default_temp():
    """The system's temporary directory, an allowed place for scratch runs."""
    return Path(tempfile.gettempdir())


def _home():
    home = os.environ.get("HOME") or os.path.expanduser("~")
    return Path(os.path.realpath(home)) if home else None


def _contains(outer, inner):
    """Whether inner is outer or below it (both physical)."""
    return inner == outer or outer in inner.parents


def _first_link(given):
    """The first symbolic link among the components of given, and its target."""
    current = Path(given.anchor)
    for part in given.parts[1:]:
        if part == "..":
            current = current.parent
            continue
        current = current / part
        if current.is_symlink():
            return current, os.readlink(current)
    return None, None


def _is_empty(path):
    with os.scandir(path) as entries:
        return next(entries, None) is None


def _is_marked(path):
    marker = path / MARKER
    return marker.is_file() and not marker.is_symlink()


def _mount_id(fd):
    """The id of the mount the open directory fd is on, or None."""
    try:
        with open(f"/proc/self/fdinfo/{fd}", encoding="ascii") as info:
            for line in info:
                if line.startswith("mnt_id:"):
                    return int(line.split()[1])
    except (OSError, ValueError):
        pass
    return None


def _same_mount(outer, inner):
    """Whether the directory open at inner (opened below outer) is on outer's
    mount: the same device and, where the kernel says, the same mount id (a
    bind mount of the same file system has its parent's device)."""
    a, b = os.fstat(outer), os.fstat(inner)
    if a.st_dev != b.st_dev:
        return False
    first, second = _mount_id(outer), _mount_id(inner)
    return first is None or second is None or first == second


class WorkDir:
    """A directory accepted as the caller's own; path is its physical path,
    fd a handle on it opened when it was accepted (None in a dry run of a
    directory that is not there)."""

    def __init__(self, path, by, dry_run):
        self.path = path
        self.by = by
        self.dry_run = dry_run
        self.is_place = False
        self.fd = None

    def __del__(self):
        self.close()

    def close(self):
        if self.fd is not None:
            os.close(self.fd)
            self.fd = None

    def _say(self, text):
        print(f"{self.by}: {text}", file=sys.stderr)

    def _open(self):
        """Opens the accepted directory; it must still be the one checked."""
        named = os.lstat(self.path)
        fd = os.open(self.path, DIRECTORY_FLAGS)
        opened = os.fstat(fd)
        if (opened.st_dev, opened.st_ino) != (named.st_dev, named.st_ino):
            os.close(fd)
            raise Refused(f"refusing {self.path}: it changed while it was checked")
        self.fd = fd

    def _remove_in(self, parent, name, where):
        """Removes the entry name of the directory open at parent, without
        following a link it is or holds and without crossing a mount."""
        try:
            status = os.lstat(name, dir_fd=parent)
        except FileNotFoundError:
            return
        if self.dry_run:
            self._say(f"would remove {where}")
            return
        if not stat.S_ISDIR(status.st_mode):
            os.unlink(name, dir_fd=parent)
            return
        fd = os.open(name, DIRECTORY_FLAGS, dir_fd=parent)
        try:
            opened = os.fstat(fd)
            if (opened.st_dev, opened.st_ino) != (status.st_dev, status.st_ino):
                raise Refused(f"refusing to remove {where}: it changed while it was being removed")
            if not _same_mount(parent, fd):
                raise Refused(f"refusing to remove {where}: it is a mount point (another file system, or a bind mount); "
                              f"nothing below it was removed")
            self._empty(fd, where)
        finally:
            os.close(fd)
        os.rmdir(name, dir_fd=parent)

    def _empty(self, fd, where, keep=()):
        for entry in sorted(os.listdir(fd)):
            if entry not in keep:
                self._remove_in(fd, entry, f"{where}/{entry}")

    def clean(self):
        """Removes everything in the directory but the marker."""
        if self.fd is not None:
            self._empty(self.fd, str(self.path), keep=(MARKER,))

    def remove(self, relative):
        """Removes relative (a path below the directory, no '..', no link
        among its parents, no mount point on the way) if it is there."""
        parts = Path(relative).parts
        if not parts or Path(relative).is_absolute() or any(p in ("..", ".") for p in parts):
            raise Refused(f"refusing to remove '{relative}' in {self.path}: it must be a plain relative path below it")
        if self.fd is None:
            return
        current = os.dup(self.fd)
        try:
            where = self.path
            for part in parts[:-1]:
                where = where / part
                try:
                    status = os.lstat(part, dir_fd=current)
                except FileNotFoundError:
                    return
                if stat.S_ISLNK(status.st_mode):
                    raise Refused(f"refusing to remove '{relative}' in {self.path}: {where} is a symbolic link "
                                  f"(to {os.readlink(part, dir_fd=current)})")
                if not stat.S_ISDIR(status.st_mode):
                    return
                inner = os.open(part, DIRECTORY_FLAGS, dir_fd=current)
                if not _same_mount(current, inner):
                    os.close(inner)
                    raise Refused(f"refusing to remove '{relative}' in {self.path}: {where} is a mount point")
                os.close(current)
                current = inner
            self._remove_in(current, parts[-1], str(where / parts[-1]))
        finally:
            os.close(current)

    def delete(self):
        """Removes the directory itself, the marker with it."""
        if self.fd is None:
            return
        if self.dry_run:
            self._say(f"would remove {self.path}")
            return
        parent = os.open(self.path.parent, os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC)
        try:
            named = os.lstat(self.path.name, dir_fd=parent)
            held = os.fstat(self.fd)
            if (named.st_dev, named.st_ino) != (held.st_dev, held.st_ino):
                raise Refused(f"refusing to remove {self.path}: another directory took its name")
            self._empty(self.fd, str(self.path))
            os.rmdir(self.path.name, dir_fd=parent)
        finally:
            os.close(parent)
        self.close()


def claim(path, by, within, allow_root=False, dry_run=False, root=ROOT, adopt=False):
    """Accepts path as by's own work directory and returns it as a WorkDir,
    creating it (with the marker) when it is missing; raises Refused. With
    adopt, a non-empty unmarked directory under build/ is accepted (and
    marked) because the caller says it is one (the adopt command)."""
    text = os.fspath(path)
    if not text:
        raise Refused(f"refusing an empty path: {by} was given no directory")
    # Absolute but not normalised: a '..' stays for the kernel to resolve.
    given = Path(text) if os.path.isabs(text) else Path(os.getcwd(), text)

    def refuse(reason):
        raise Refused(f"refusing {text} as a work directory: {reason}")

    itself = str(given).rstrip("/") or "/"
    if os.path.islink(itself):
        refuse(f"it is a symbolic link (to {os.readlink(itself)}), not a directory of its own")
    physical = Path(os.path.realpath(given))
    if physical == Path("/"):
        refuse("it is the root directory /")
    home = _home()
    if home is not None:
        if physical == home:
            refuse(f"it is the home directory ({home})")
        if _contains(physical, home):
            refuse(f"it ({physical}) contains the home directory {home}")
    repository = Path(os.path.realpath(root))
    if physical == repository:
        refuse(f"it is the repository ({repository})")
    if _contains(physical, repository):
        refuse(f"it ({physical}) contains the repository {repository}")

    places = [Path(os.path.realpath(w)) for w in within]
    if not places:
        refuse("no allowed place was named (--within)")
    if not any(p in physical.parents or (allow_root and physical == p) for p in places):
        allowed = " or ".join(str(p) for p in places)
        if physical in places:
            refuse(f"it is the allowed place {physical} itself, not a directory under it")
        link, target = _first_link(given)
        if link is not None:
            refuse(f"the component {link} is a symbolic link (to {target}), so the path leads to {physical}, "
                   f"outside {allowed}")
        if ".." in Path(text).parts:
            refuse(f"'..' in the path leads to {physical}, outside {allowed}")
        refuse(f"its physical path {physical} is not under {allowed}")

    own = WorkDir(physical, by, dry_run)
    if physical in places:
        # The allowed place itself (bin/build's default, build/), accepted
        # only with allow_root: never marked, never emptied or removed.
        own.is_place = True
        if not physical.exists():
            # A fresh checkout has no build/ yet: it is made here, as a
            # work directory under it would be (a dry run only says so).
            if dry_run:
                own._say(f"would use {physical}: created")
                return own
            os.makedirs(physical, exist_ok=True)
        own._open()
        return own
    if os.path.lexists(physical) and not physical.is_dir():
        refuse(f"{physical} is not a directory")
    build = Path(os.path.realpath(repository / "build"))
    if not physical.exists():
        how = "created"
    elif _is_marked(physical):
        how = None
    elif _is_empty(physical):
        how = "took over (it was empty)"
    elif adopt and build in physical.parents:
        how = "adopted (named a work directory by hand: tools/workdir.py adopt)"
    elif physical.parent == build and physical.name in DEFAULTS:
        how = "adopted (build/" + physical.name + ", a script's default directory, made before the marker existed)"
    elif physical.parent not in places and _is_marked(physical.parent):
        how = f"adopted (inside the work directory {physical.parent}, made before the marker existed)"
    else:
        hint = ""
        if build in physical.parents:
            hint = (f"; if it is a work directory of the repository's scripts from before the marker, mark it once: "
                    f"tools/workdir.py adopt --by {by} --within {build} {physical}")
        refuse(f"{physical} is not empty and has no {MARKER}; it is not a work directory of {by}{hint}")
    if dry_run:
        own._say(f"would use {physical}" + (f": {how}" if how else ", marked as a work directory"))
        if physical.exists():
            own._open()
        return own
    if how:
        physical.mkdir(parents=True, exist_ok=True)
    own._open()
    if how:
        text = (f"Tavern work directory: {by} {how}.\n"
                f"The repository's scripts may empty it (tools/workdir.py).\n").encode()
        try:
            fd = os.open(MARKER, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW | os.O_CLOEXEC, 0o644, dir_fd=own.fd)
        except FileExistsError:
            own.close()
            refuse(f"{physical / MARKER} appeared while it was checked, and is not a marker this module wrote")
        with os.fdopen(fd, "wb") as marker:
            marker.write(text)
    return own


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("action", choices=["claim", "clean", "remove", "delete", "adopt"])
    parser.add_argument("--by", required=True, help="the script's name, for the messages")
    parser.add_argument("--within", action="append", default=[], help="an allowed place (repeatable)")
    parser.add_argument("--allow-root", action="store_true",
                        help="accept the allowed place itself (it is then never emptied or marked)")
    parser.add_argument("--dry-run", action="store_true", help="decide and print, change nothing")
    parser.add_argument("path")
    parser.add_argument("children", nargs="*")
    args = parser.parse_args(argv)
    if args.children and args.action != "remove":
        parser.error("only remove takes children")
    try:
        own = claim(args.path, args.by, args.within, allow_root=args.allow_root, dry_run=args.dry_run,
                    adopt=args.action == "adopt")
        if args.action == "clean":
            if own.is_place:
                raise Refused(f"refusing to empty {own.path}: it is the allowed place itself and holds the "
                              f"directories of other runs; name a directory under it")
            own.clean()
        elif args.action == "remove":
            for child in args.children:
                own.remove(child)
        elif args.action == "delete":
            if own.is_place:
                raise Refused(f"refusing to remove {own.path}: it is the allowed place itself")
            own.delete()
        elif args.action == "adopt" and own.is_place:
            raise Refused(f"refusing to adopt {own.path}: it is the allowed place itself")
    except Refused as refusal:
        print(f"{args.by}: {refusal}", file=sys.stderr)
        return 2
    if args.dry_run:
        print(f"{args.by}: dry run: would {args.action} {own.path}", file=sys.stderr)
    print(own.path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
