# SPDX-License-Identifier: GPL-3.0-or-later
# Sourced by the repository's shell scripts (after they set ROOT) before
# they empty or remove anything in a directory given to them. The rules live
# in one place, tools/workdir.py (see there): the physical path is resolved,
# and only a directory recognised as a work directory (its marker file, or a
# new or empty one, or one under build/ from before the marker) inside the
# allowed places is touched. A refusal prints the path and the reason and
# ends the script with status 2.
#
#   workdir_claim  --by NAME --within DIR [--within DIR...] [--allow-root] PATH
#                       accept PATH (created when missing); WORKDIR is set to
#                       its physical path
#   workdir_clean  ...the same... PATH          empty it (the marker stays)
#   workdir_remove ...the same... PATH CHILD... remove CHILD (relative) in it
#   workdir_delete ...the same... PATH          remove it altogether
#
# Every function exits the script on a refusal, so it must not be called
# inside $(...).

: "${ROOT:?tools/workdir.sh needs ROOT, the repository}"

workdir_run() {
    action="$1"
    shift
    WORKDIR="$(python3 -I "$ROOT/tools/workdir.py" "$action" "$@")" || exit 2
}

workdir_claim() { workdir_run claim "$@"; }
workdir_clean() { workdir_run clean "$@"; }
workdir_remove() { workdir_run remove "$@"; }
workdir_delete() { workdir_run delete "$@"; }

# The system's temporary directory, an allowed place for scratch runs.
workdir_temp() { printf '%s\n' "${TMPDIR:-/tmp}"; }
