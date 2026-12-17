#!/usr/bin/env python3
"""
Fails on any seconds<->beats conversion under magda/ that is not on the reviewed list.

Beats are authoritative; a conversion is allowed only at a boundary (audio clock, recording,
an audio file's own seconds, fades, readouts). Every allowed line is recorded word for word in
scripts/time_beats_allowlist.txt. A new or edited conversion line fails, and so does a listed
line that no longer exists, so the list only shrinks.

Usage:
  scripts/time_beats_guard.py           # check; exit 1 on any unlisted or stale entry
  scripts/time_beats_guard.py --prune   # drop stale entries (never adds one)

The commit hook also refuses a staged allowlist with new entries unless
MAGDA_TIME_BEATS_APPROVED=1 is set by the project owner for that commit.
"""

import argparse
import os
import re
import subprocess
import sys
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ALLOWLIST = ROOT / "scripts" / "time_beats_allowlist.txt"
SOURCE_EXTENSIONS = {".h", ".hpp", ".cpp", ".mm"}

PATTERNS = [
    # Tempo map and state conversions.
    re.compile(r"\b(timeToBeats?|beats?ToTime|secondsToBeats|beatsToSeconds)\s*\("),
    # Hand-rolled tempo maths: x * bpm / 60, x * 60 / bpm, bpm / 60, 60 / bpm.
    re.compile(r"(?i)[*/]\s*60(\.0+)?\b[^;]*?\b\w*(bpm|tempo)"),
    re.compile(r"(?i)\b\w*(bpm|tempo)\w*(\(\))?\s*/\s*60(\.0+)?\b"),
    re.compile(r"(?i)\b60(\.0+)?\s*/\s*\w*(bpm|tempo)"),
    # Seconds-per-beat shortcuts.
    re.compile(r"(?i)\b(get)?(seconds_?per_?beat|beats_?per_?second)\b"),
]


def conversion_lines(path: Path) -> list[str]:
    """Stripped code lines of one file that convert; comments are skipped."""
    found = []
    in_block = False
    for raw in path.read_text(errors="ignore").split("\n"):
        line = raw.strip()
        if in_block:
            if "*/" in line:
                in_block = False
                line = line.split("*/", 1)[1].strip()
            else:
                continue
        if line.startswith("/*") and "*/" not in line:
            in_block = True
            continue
        if line.startswith(("//", "*")):
            continue
        code = line.split("//", 1)[0]
        if any(p.search(code) for p in PATTERNS):
            found.append(line)
    return found


def scan() -> Counter:
    seen = Counter()
    for path in sorted((ROOT / "magda").rglob("*")):
        if path.suffix in SOURCE_EXTENSIONS and path.is_file():
            rel = path.relative_to(ROOT).as_posix()
            for line in conversion_lines(path):
                seen[(rel, line)] += 1
    return seen


def parse_allowlist(text: str) -> Counter:
    allowed = Counter()
    for raw in text.split("\n"):
        if not raw.strip() or raw.startswith("#"):
            continue
        rel, _, line = raw.partition(" | ")
        allowed[(rel, line)] += 1
    return allowed


def read_allowlist() -> Counter:
    return parse_allowlist(ALLOWLIST.read_text())


def write_allowlist(entries: Counter) -> None:
    header = [line for line in ALLOWLIST.read_text().split("\n") if line.startswith("#")]
    body = [f"{rel} | {line}" for (rel, line), n in sorted(entries.items()) for _ in range(n)]
    ALLOWLIST.write_text("\n".join(header + body) + "\n")


def git_allowlist(revision: str) -> Counter:
    """The allowlist at a revision ("HEAD", or "" for the index); empty when it has none."""
    rel = ALLOWLIST.relative_to(ROOT).as_posix()
    shown = subprocess.run(
        ["git", "show", f"{revision}:{rel}"],
        cwd=ROOT, capture_output=True, text=True, check=False,
    )
    return parse_allowlist(shown.stdout) if shown.returncode == 0 else Counter()


def staged_additions() -> list[str]:
    """Entries the staged allowlist adds over HEAD, counted, so a reorder adds nothing."""
    added = git_allowlist("") - git_allowlist("HEAD")
    return [f"{rel} | {line}" for (rel, line), n in sorted(added.items()) for _ in range(n)]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[1])
    parser.add_argument("--prune", action="store_true", help="drop stale entries only")
    parser.add_argument("--staged", action="store_true", help="also refuse unapproved additions")
    args = parser.parse_args()

    if args.staged and os.environ.get("MAGDA_TIME_BEATS_APPROVED") != "1":
        added = staged_additions()
        for line in added:
            print(f"ADDED     {line}")
        if added:
            print("\nNew allowlist entries need the project owner: MAGDA_TIME_BEATS_APPROVED=1.")
            return 1

    seen = scan()
    allowed = read_allowlist()
    unlisted = seen - allowed
    stale = allowed - seen

    if args.prune:
        write_allowlist(allowed - stale)
        print(f"Pruned {sum(stale.values())} stale entr(ies).")
        stale = Counter()

    for (rel, line), _ in sorted(unlisted.items()):
        print(f"UNLISTED  {rel}: {line}")
    for (rel, line), _ in sorted(stale.items()):
        print(f"STALE     {rel}: {line}")

    if unlisted:
        print(
            "\nA seconds<->beats conversion that is not on the reviewed list. Keep the value in"
            "\nbeats. Only the project owner adds to scripts/time_beats_allowlist.txt."
        )
    if stale:
        print("\nListed lines are gone: run scripts/time_beats_guard.py --prune.")
    return 1 if unlisted or stale else 0


if __name__ == "__main__":
    sys.exit(main())
