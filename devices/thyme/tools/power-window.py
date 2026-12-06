#!/usr/bin/env python3
"""Summarize two version 1 cputop --snapshot captures from the same boot."""

import argparse
from dataclasses import dataclass, field
from pathlib import Path


@dataclass
class Snapshot:
    started: int
    completed: int
    ticks: dict = field(default_factory=dict)
    running: dict = field(default_factory=dict)
    sysctls: dict = field(default_factory=dict)


def read_snapshot(path):
    snapshot = None
    for fields in map(str.split, path.read_text().splitlines()):
        if not fields:
            continue
        tag, *values = fields
        if tag == "power_snapshot":
            if snapshot is not None or len(values) != 3 or values[0] != "1":
                raise ValueError(f"{path}: expected exactly one version 1 snapshot")
            started, completed = map(int, values[1:])
            if not 0 <= started <= completed:
                raise ValueError(f"{path}: invalid acquisition time")
            snapshot = Snapshot(started, completed)
        elif tag in ("cpu_ticks", "cpu_running", "sysctl") and snapshot is not None:
            if values == ["unavailable"] and tag != "sysctl":
                continue
            if tag == "sysctl":
                name, value = values
                snapshot.sysctls[name] = None if value == "unavailable" else int(value)
                continue
            index, *row = map(int, values)
            target = snapshot.ticks if tag == "cpu_ticks" else snapshot.running
            valid = (
                len(row) == 4 and all(0 <= tick < 2**32 for tick in row)
                if tag == "cpu_ticks"
                else len(row) == 2 and row[0] >= 0 and row[1] in (0, 1)
            )
            if index < 0 or index in target or not valid:
                raise ValueError(f"{path}: invalid {tag} row for index {index}")
            target[index] = row
    if snapshot is None:
        raise ValueError(f"{path}: no version 1 snapshot")
    return snapshot


def cpu_window(first, last):
    indices = first.ticks.keys()
    if not indices or not (indices == last.ticks.keys() == first.running.keys() == last.running.keys()):
        raise ValueError("incomplete or changed CPU coverage")
    if first.running != last.running:
        raise ValueError("CPU slot or online state changed between snapshots")
    slots = {}
    for index, (slot, running) in first.running.items():
        if not running or slot in slots:
            raise ValueError("CPU coverage requires distinct online slots at both endpoints")
        delta = tuple((b - a) % 2**32 for a, b in zip(first.ticks[index], last.ticks[index]))
        if not sum(delta):
            raise ValueError(f"CPU slot {slot} has no accounting ticks in this interval")
        slots[slot] = delta
    return slots


def temperature(snapshot, key, unavailable):
    value = snapshot.sysctls.get("kern.hakios." + key)
    return None if value is None or value == unavailable else value


def report_temperature(label, first, last, scale, elapsed):
    if first is None or last is None:
        print(f"{label}: unavailable at one or both endpoints")
        return
    slope = (last - first) / scale * 60 / elapsed
    print(f"{label}: {first / scale:.1f} to {last / scale:.1f} °C ({slope:+.2f} °C/min between endpoints)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("first", type=Path)
    parser.add_argument("last", type=Path)
    args = parser.parse_args()
    try:
        first, last = map(read_snapshot, (args.first, args.last))
        if last.started <= first.completed:
            raise ValueError("snapshot acquisition times overlap or run backward")
        elapsed = (last.started - first.started) / 1e9
        slots = cpu_window(first, last)
    except (OSError, ValueError) as error:
        parser.exit(1, f"power-window: {error}\n")

    print(f"Acquisition starts: {elapsed:.6f} s apart")
    print("CPU slot        user  system    idle    nice")
    for slot, ticks in [*sorted(slots.items()), ("all", tuple(map(sum, zip(*slots.values()))))]:
        total = sum(ticks)
        fractions = " ".join(f"{tick / total:7.1%}" for tick in ticks)
        print(f"{slot!s:>8}     {fractions}")
    report_temperature(
        "Hottest chip sensor",
        temperature(first, "thermal_hottest", -32768), temperature(last, "thermal_hottest", -32768),
        10, elapsed,
    )
    report_temperature(
        "Battery sensor",
        temperature(first, "battery_temperature_c", -273), temperature(last, "battery_temperature_c", -273),
        1, elapsed,
    )


if __name__ == "__main__":
    main()
