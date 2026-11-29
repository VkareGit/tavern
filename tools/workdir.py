#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Decide whether a directory is a script's own work directory, and clean it.

Every script and test program of the repository that deletes or empties a
directory given to it (an option such as --dir, --out or --work, or a
variable such as TAVERN_CHECK_DIR) does it through this module, directly
(Python) or through tools/workdir.sh (shell), so there is one set of rules:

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
       - an existing, non-empty directory without the marker file.
  3. Accepted: a directory carrying the marker file MARKER (written by this
     module when it created or took over the directory); a missing one
     (created, with the marker); an empty one (taken over, the marker
     written); and, because the directories under build/ predate the
     marker, a non-empty one whose physical path is under
     <repository>/build/ (adopted, the marker written).

Only then is anything removed, and only inside the physical path, with
shutil.rmtree's protection against symbolic links (a link inside is removed,
never followed). The marker stays when a directory is emptied.

Command line (tools/workdir.sh wraps it):

  workdir.py claim  --by NAME --within DIR... [--allow-root] [--dry-run] PATH
  workdir.py clean  ...same... PATH            empty it, keep the marker
  workdir.py remove ...same... PATH CHILD...   remove CHILD (relative) in it
  workdir.py delete ...same... PATH            remove it, marker and all

claim, clean and remove print the physical path on success; every action
exits with 2 after printing "NAME: refusing ...: REASON" on a refusal.
--dry-run decides and prints what it would do, and creates, writes and
removes nothing (the way to show the refusals for the real home directory
and the real repository).
"""
import argparse
import os
import shutil
import stat
import sys
import tempfile
from pathlib import Path

MARKER = ".tavern-workdir"
ROOT = Path(os.path.realpath(Path(__file__).resolve().parent.parent))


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


class WorkDir:
    """A directory accepted as the caller's own; path is its physical path."""

    def __init__(self, path, by, dry_run):
        self.path = path
        self.by = by
        self.dry_run = dry_run
        self.is_place = False

    def _say(self, text):
        print(f"{self.by}: {text}", file=sys.stderr)

    def _remove_entry(self, entry):
        """Removes one entry without following a link it is or holds."""
        try:
            mode = os.lstat(entry).st_mode
        except FileNotFoundError:
            return
        if self.dry_run:
            self._say(f"would remove {entry}")
            return
        if stat.S_ISDIR(mode):
            shutil.rmtree(entry)
        else:
            os.unlink(entry)

    def clean(self):
        """Removes everything in the directory but the marker."""
        if not self.path.exists():
            return
        for entry in sorted(self.path.iterdir()):
            if entry.name != MARKER:
                self._remove_entry(entry)

    def remove(self, relative):
        """Removes relative (a path below the directory, no '..', no link
        among its parents) if it is there."""
        parts = Path(relative).parts
        if not parts or Path(relative).is_absolute() or any(p in ("..", ".") for p in parts):
            raise Refused(f"refusing to remove '{relative}' in {self.path}: it must be a plain relative path below it")
        current = self.path
        for part in parts[:-1]:
            current = current / part
            if current.is_symlink():
                raise Refused(f"refusing to remove '{relative}' in {self.path}: {current} is a symbolic link "
                              f"(to {os.readlink(current)})")
            if not current.is_dir():
                return
        self._remove_entry(current / parts[-1])

    def delete(self):
        """Removes the directory itself, the marker with it."""
        if not self.path.exists():
            return
        if self.dry_run:
            self._say(f"would remove {self.path}")
            return
        shutil.rmtree(self.path)


def claim(path, by, within, allow_root=False, dry_run=False, root=ROOT):
    """Accepts path as by's own work directory and returns it as a WorkDir,
    creating it (with the marker) when it is missing; raises Refused."""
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
        return own
    marker = physical / MARKER
    if os.path.lexists(physical) and not physical.is_dir():
        refuse(f"{physical} is not a directory")
    if not physical.exists():
        how = "created"
    elif marker.is_file() and not marker.is_symlink():
        how = None
    elif _is_empty(physical):
        how = "took over (it was empty)"
    elif Path(os.path.realpath(repository / "build")) in physical.parents:
        how = "adopted (under build/, made before the marker existed)"
    else:
        refuse(f"{physical} is not empty and has no {MARKER}; it is not a work directory of {by}")
    if dry_run:
        own._say(f"would use {physical}" + (f": {how}" if how else ", marked as a work directory"))
        return own
    if how:
        physical.mkdir(parents=True, exist_ok=True)
        marker.write_text(f"Tavern work directory: {by} {how}.\n"
                          f"The repository's scripts may empty it (tools/workdir.py).\n")
    return own


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("action", choices=["claim", "clean", "remove", "delete"])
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
        own = claim(args.path, args.by, args.within, allow_root=args.allow_root, dry_run=args.dry_run)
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
    except Refused as refusal:
        print(f"{args.by}: {refusal}", file=sys.stderr)
        return 2
    if args.dry_run:
        print(f"{args.by}: dry run: would {args.action} {own.path}", file=sys.stderr)
    print(own.path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
