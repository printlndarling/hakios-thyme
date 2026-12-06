#!/usr/bin/env python3
"""Make a SQLite database and WAL for the HFSX return test, or verify them from its image."""
import argparse
from contextlib import closing
from pathlib import Path
import shutil
import sqlite3
import subprocess
import tempfile

DATABASE = "session.sqlite"
WAL = DATABASE + "-wal"
TABLE_ROWS = [(1, "checkpointed"), (2, "committed in WAL")]


def verify_rows(database, expected):
    with closing(sqlite3.connect(database.resolve().as_uri() + "?mode=ro", uri=True)) as connection:
        integrity = connection.execute("PRAGMA integrity_check").fetchall()
        rows = connection.execute("SELECT id, note FROM entries ORDER BY id").fetchall()
    if integrity != [("ok",)] or rows != expected:
        raise RuntimeError(f"{database.name}: integrity={integrity}, rows={rows}")


def verify_wal(directory):
    database = directory / DATABASE
    base_only = directory / "base-only.sqlite"
    shutil.copyfile(database, base_only)
    verify_rows(base_only, TABLE_ROWS[:1])
    verify_rows(database, TABLE_ROWS)


def make_fixture(directory):
    directory.mkdir(parents=True, exist_ok=True)
    database = directory / DATABASE
    wal = directory / WAL
    if database.exists() or wal.exists():
        raise FileExistsError(f"fixture already exists in {directory}")

    with tempfile.TemporaryDirectory() as scratch:
        scratch = Path(scratch)
        seed = scratch / DATABASE
        seed_wal = scratch / WAL
        captured = scratch / "captured"
        captured.mkdir()
        with closing(sqlite3.connect(seed, isolation_level=None)) as connection:
            connection.execute("PRAGMA page_size=4096")
            connection.execute("PRAGMA journal_mode=WAL")
            connection.execute("PRAGMA synchronous=FULL")
            connection.execute("PRAGMA cache_size=8")
            connection.execute("CREATE TABLE entries (id INTEGER PRIMARY KEY, note TEXT, data BLOB)")
            connection.execute("INSERT INTO entries (id, note) VALUES (?, ?)", TABLE_ROWS[0])
            connection.execute("PRAGMA wal_checkpoint(TRUNCATE)")
            connection.execute("INSERT INTO entries (id, note) VALUES (?, ?)", TABLE_ROWS[1])
            committed_size = seed_wal.stat().st_size

            # Leave uncommitted frames after the valid commit in the captured WAL.
            connection.execute("BEGIN IMMEDIATE")
            connection.execute("INSERT INTO entries VALUES (3, 'uncommitted', zeroblob(262144))")
            if not 32 < committed_size < seed_wal.stat().st_size < 1024 * 1024:
                raise RuntimeError("fixture WAL needs both committed and uncommitted frames")
            shutil.copyfile(seed, captured / DATABASE)
            shutil.copyfile(seed_wal, captured / WAL)

        verify_wal(captured)
        shutil.copyfile(captured / DATABASE, database)
        shutil.copyfile(captured / WAL, wal)


def verify_image(image):
    with tempfile.TemporaryDirectory() as scratch:
        scratch = Path(scratch)
        for name in (DATABASE, WAL):
            with (scratch / name).open("wb") as stream:
                subprocess.run(
                    ["7z", "x", "-tHFS", "-so", "--", str(image.resolve()), f"Data/d/{name}"],
                    stdout=stream,
                    check=True,
                )
        verify_wal(scratch)
    print("SQLite integrity_check passed, committed WAL row recovered and uncommitted row absent")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    actions = parser.add_subparsers(required=True)
    make = actions.add_parser("make", help="write a fixture directory")
    make.add_argument("path", metavar="directory", type=Path)
    make.set_defaults(action=make_fixture)
    verify = actions.add_parser("verify", help="verify the database and WAL in a QEMU HFSX image")
    verify.add_argument("path", metavar="image", type=Path)
    verify.set_defaults(action=verify_image)
    args = parser.parse_args()
    args.action(args.path)


if __name__ == "__main__":
    main()
