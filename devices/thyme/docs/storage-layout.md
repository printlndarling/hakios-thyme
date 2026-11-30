# THYME storage layout

Date: 2026-11-03

This is a read-only description from `ufs=1` logs. It is not an accepted write
plan.

## UFS logical units

| Unit | Size | Contents |
|---|---:|---|
| 0 | 119688 MB | Android GPT: boot, super, userdata, firmware |
| 1 | 16 MB | small GPT |
| 2 | 16 MB | small GPT |
| 3 | 32 MB | small GPT |
| 4 | 2176 MB | dynamic metadata / secondary GPT |
| 5 | 64 MB | small GPT |

The main Android GPT has valid CRCs. `super` is LBA 516096..2744319 (8.50 GB).
`userdata` is LBA 2785280..30640122 (about 111.4 GB) and ends within 24 KB of
the end of LUN 0.

## Android dynamic partitions

`tools/ufs-super.py` validates both metadata slots and reports:

- `product_a`: 3.43 GB;
- `system_a`: 896 MB;
- `system_ext_a`: 812 MB;
- `vendor_a`: 1.15 GB;
- `odm_a` and `mi_ext_a`: small;
- `qti_dynamic_partitions_a`: 6.25 GB used, 2.24 GB uncovered;
- slot B logical partitions are empty.

All liblp geometry, header and table SHA-256 checks passed.

## Persistent-storage gates

There is no free GPT partition. There is 2.24 GB of unused space inside
`super`, but the current 2.5 GB RAM system image does not fit there unchanged.
Possible future designs, in order of risk:

1. Build a smaller HakiOS system image and allocate it entirely inside the
   unused `super` extents after an accepted liblp metadata design.
2. Use a file-backed data volume inside Android `userdata`; this needs an F2FS
   read/write path or an Android-side provisioning/boot protocol.
3. Shrink or repartition `userdata` to create a dedicated `darwin` partition.
   This is destructive and requires explicit user authorization plus a tested
   backup/recovery path.

None of these writes is enabled by the current port. The Android partitions and
all existing data remain untouched.

## Since this description (2026-11-15)

The port now carries the store this layout was written for: `userland/src/var_store.c` packs
`/private/var` into a two-slot archive written through `/dev/rufs_darwin` at block 2097152,
and `drivers/storage/hakios.ufs.c` opens, with `ufs_write=1` only, darwin from block 2042368
on -- a packed store and a writable HFS+ data volume. `tools/darwin-write.py` is the only
writer of darwin from Android, with the GPT, by-name, bounds and read-back checks in its
header. None of it has been exercised on thyme, and nothing here is a write plan: a write
that changes darwin's contents needs the owner's explicit authorization.

## Selecting a data format (2026-11-27)

The HFS+ data volume starts at block 2042368 of `darwin` and covers the
two raw `var_store` slots beginning at block 2097152. A device can use one
of these data formats for this region. The kernel checks both HFS volume
header locations before allowing a raw archive save or erase. Finding a
header or failing to read it refuses the write claim. When init mounts
persistent HFS+, it skips restoring a raw archive over that filesystem.

The media checks and archive recovery fixtures passed on the host. The
attached thyme has no `darwin`; a physical save, reboot and restore
remain pending. See the [installation verification record](../../../docs/install-safe.md).

## Dual-mode storage backend: RAM Edition vs. Installed Edition (2026-11-30)

Both official delivery modes share `userland/src/init.c` and
`userland/src/var_store.c`:

- **RAM Edition**: `/private/var` is mounted as `ramfs` with zero UFS writes.
  When `var_store=1` is passed and `/dev/rufs_darwin` is absent, `init`
  automatically checks for an optional seed archive at `/redwood/share/var.store`
  and runs `var_store load /redwood/share/var.store` before starting `launchd`.
  Live state can be exported at any time via `var_store save FILE` over HDB.
- **Installed Edition**: `/private/var` uses the dedicated `darwin` UFS
  partition (either mounted directly as persistent journaled HFS+ from block
  `2042368`, or backed by the two 2 GiB `var_store` slots at block `2097152`
  with `ufs_write=1`). Production `var_store` preserves all user-data
  directories (`Photos`, `PhotoData`, `Health`, `Reminders`,
  `Application Support`, `Calendar`, `chronod`, containers, keychain, and
  preferences), skipping only ephemeral runtime directories (`tmp`, `run`, `vm`,
  `log`, `logs`, `db/diagnostics`, `db/uuidtext`, `jb`).
