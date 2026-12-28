# Bcachefs Common V2 migration

## Single-member Bcachefs 1.3

The standalone Common V2 provider formats and mounts a bounded offline profile. It uses native inode v3 records, one snapshot and subvolume, 4 KiB blocks, 512 KiB buckets, CRC32C metadata, and uncompressed data with the native data checksum option set to none. All storage callbacks go through the host. The installed driver has no external library imports.

- The writer accepts 128 MiB through 2 GiB in whole buckets, with logical sectors through 4 KiB. It requires exclusive, durable write access.
- The root holds up to 20 regular files. The limits are 63 printable ASCII bytes per name, 64 MiB per file and 64 physical runs. Directory hash collisions are refused. No subdirectory creation, compression, encryption, replication, erasure coding or snapshot management is exposed.
- The module supports create, read, overwrite, truncate, rename, remove, sync, metadata checks, allocation queries, relocation, growth gaps and repair of stale checkpoint copies. Sequential appends can buffer up to 2 MiB until sync, unmount or another operation requires the data.
- Mount checks the complete single-leaf layout. Recognition of other native single-member media does not authorise writing them. Arbitrary packed multi-set namespaces, multi-level trees, unclean foreign journals and foreign-system writes back to this profile remain unqualified.

## Qualification

[Linux and packaged media tests](https://github.com/Infiltrator-Projects/Filesystem-Bcachefs/actions/runs/52219441620) ran at `e2f2edcef4ec10690c460fbc77677e1415c165a8`. The guest booted Ubuntu kernel 6.8.0-163-generic under QEMU and mounted each provider-created image read-only. The guest compared a 16,515,075-byte binary and a second file at both 512- and 4096-byte logical sectors. Host hashes confirmed unchanged images. The independent tools checked empty and populated disks, plus both full Defragmenter images. The inverse direction currently covers recognition of an independently formatted disk.

`make check` runs the provider, format and recovery suites with the pinned Common headers. Four durable barriers, two policies and two sector sizes exercise 16 interruptions. CI repeats the checks under sanitizers and exercises the extracted release package with the production media worker. These tests cover interruption at completed flushes. Torn sectors, physical boot and arbitrary native journal replay remain unverified.

## Earlier recognition work

Independent recognition implements native superblock layout, single-device membership, CRC32C/CRC64 (with native seed variants), copy identity and sequence selection, and length-bounded typed fields. Reference: [pinned original format and checksum code](https://github.com/Infiltrator-Projects/Filesystems/tree/101026021d9088d80b7f0f472d9061f0e2c688a3/native/filesystems/bcachefs). Original source attribution remains intact; new code is GPL-3.0-or-later.

CORE PROBE only. The following is the initial migration checkpoint; subsequent sections record structural root-node and packed-key decoding. Full B-tree traversal and effective key-set merge, journal and snapshot visibility, allocation, namespace, checksummed payloads, mutation, defragmentation, recovery and physical BOOT/kernel qualification remain outstanding. The [v0.1.0 runtime release](https://github.com/Infiltrator-Projects/Filesystem-Bcachefs/releases/tag/v0.1.0) is published with amd64 DEB and native RUN assets; this does not qualify additional operations. Independent media and sanitizer results must be verified at the exact revision.

## Native journal bootstrap

Recognition now validates declared journal buckets and non-overlapping journal ranges against the member geometry, matches redundant member identities, and decodes clean-section journal record lengths, native root key shape and single-member pointer bounds. At this bootstrap checkpoint root-node reading and node-local key decoding remained outstanding; the next section records their implementation. Journal reconciliation, allocation generations and namespace traversal remain outstanding. Checksummed malformed journal and root fixtures are mandatory in CI.

## Native root-node decoding

The clean-section root decoder now validates the pointed-to native B-tree node, its checksum and set sequence, tree identity/level, packed format field widths and base ranges, and ordered logical key positions. Tests exercise packed cross-word keys, malformed format, duplicate logical keys and damaged node checksums. This is development evidence only until exact CI completes; full journal ordering, allocation ownership, B-tree descent/merge and snapshot-aware namespace remain outstanding.

Root pointers are additionally bound to the exact native maximum position and v2 minimum position/sequence. Range-updated pointers are explicitly unsupported. The regression exercises a separate appended bset checksum, mismatched key bounds, stale node sequence and uncommitted journal sequence; this does not implement effective set merging or allocation ownership.
