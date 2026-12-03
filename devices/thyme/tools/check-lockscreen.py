#!/usr/bin/env python3
"""Verify the scripted lock-screen replay from a RAM console log."""
import argparse
import re
from pathlib import Path

FRAME_RE = r"rwtouch: frame {} (\d+)x(\d+) hash=([0-9a-f]{{8}})"
STEPS = (
    ("backlight", r"rwtouch: backlight active \(factor [1-9]\d*\)"),
    ("lock-before", FRAME_RE.format("lock-before")),
    ("lock-control", FRAME_RE.format("lock-control")),
    ("swipe", r"hakios: input: a swipe up from the bottom edge: the unlock asked for"),
    ("cover sheet dismissal", r"hakios: unlock: the cover sheet was dismissed directly"),
    ("after-unlock", FRAME_RE.format("after-unlock")),
    ("after-page", FRAME_RE.format("after-page")),
)


def verify(log):
    active, _, _ = log.partition("--- loader_return_after expired ---")
    if re.search(r"com\.apple\.backboardd[^\n]*exited due to SIG", active):
        raise ValueError("backboardd crashed during the replay window")

    position = 0
    frames = {}
    for label, pattern in STEPS:
        match = re.compile(pattern).search(active, position)
        if match is None:
            raise ValueError(f"missing replay evidence for {label}")
        if match.groups():
            frames[label] = match.groups()
        position = match.end()

    if len({sample[:2] for sample in frames.values()}) != 1:
        raise ValueError("scanout size changed during the replay")
    before, control, unlocked, page = (sample[2] for sample in frames.values())
    if unlocked in (before, control):
        raise ValueError("the unlock scanout matched a lock-screen sample")
    if page == unlocked:
        raise ValueError("the horizontal swipe left the sampled scanout unchanged")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    args = parser.parse_args()
    try:
        verify(args.log.read_text(errors="replace"))
    except (OSError, ValueError) as error:
        parser.exit(1, f"lock-screen replay: {error}\n")
    print("lock-screen replay: wake, swipe, cover-sheet dismissal and changed scanout verified")


if __name__ == "__main__":
    main()
