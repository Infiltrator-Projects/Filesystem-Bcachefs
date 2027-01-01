# Filesystem-Bcachefs

## Offline engineering handbook

The [bcachefs handbook](docs/Bcachefs.pdf) explores **B-tree keys and bucket ownership**. Its 37 pages include a worked image, annotated source, field tables, I/O traces, recovery exercises and a linked index.

The lab pins the provider source at [544aa8fff047](https://github.com/Infiltrator-Projects/Filesystem-Bcachefs/tree/544aa8fff047e928e53e5392edab0d48d69e4e7f). It exercises the stated geometry. The project’s qualification limits still apply.

Save the original PDF and extract the attached `workshop.zip`. With the Linux development tools listed in the lab, run these commands from the checkout root using a fresh study directory.

```sh
mkdir study
pdfdetach -save 1 -o study/workshop.zip docs/Bcachefs.pdf
cd study
unzip -q workshop.zip
sh run.sh
python3 construct.py empty
python3 construct.py example
cmp example.img specimen.img
```

The Python constructors use the recorded sector placements for this example. The separate compiled exercise calculates the layout through the formatter. Both work on new regular files without network access. See `START.txt` and `ORIGIN` in the attachment for prerequisites and source revisions.

## Mandatory original operating-system compatibility

**Modern implementation; original filesystem behaviour; complete native compatibility.** This is a binding engineering requirement for this provider, not a claim that qualification is already complete.

- The authoritative target is the original on-disk format and the original operating system(s) for each supported historical version and variant. Use original specifications, manuals, reference implementations and observed original-system behaviour; a modern driver or utility is an independent oracle, not a substitute for the original system.
- Media created or modified by the Common V2 provider must be recognised and usable by the original system, and original-system media must be usable by the provider. Verify bidirectional creation, reading, writing, modification, remounting and native checking/repair wherever applicable. For non-file formats, apply the equivalent native lifecycle and semantics.
- Preserve native signatures, structures, allocation rules, metadata, names, limits, feature flags, ordering, recovery semantics and variant boundaries. Implement every applicable original feature; do not invent unsupported features or silently substitute another format. Default to the original-compatible profile; later legitimate native variants must be explicitly selected where necessary.
- Better algorithms, caching, memory management, indexing, allocation and defragmentation are encouraged only when their externally observable behaviour and resulting media remain fully compatible. No private on-disk journals, reserved-field markers, proprietary extensions or modernised format semantics. Do not consume reserved space contrary to original rules.
- The production implementation remains the canonical Common V2 shared object; no kernel VFS/FUSE, external formatter or alternate production engine may substitute for it. External implementations may be used as independent test oracles only.
- Qualification must include original-system interoperability on genuine hardware or an authentic original OS running in emulation/virtualisation, including both media origins, native limits and variants, and applicable native recovery/maintenance. Record OS/version, geometry, exact source revision, operations, evidence and limitations. Modern-tool exchange, internal tests, packaging, and publication are separate evidence; none alone establishes original-system parity. Never weaken tests or report unsupported operations as successful.
- Treat any discovered incompatibility as a defect, even after a stable release. Keep implementation completion, original-system interoperability and release status distinct; explicitly record unverified scope and do not claim full compatibility before it is demonstrated.


## Single-member Bcachefs 1.3

The standalone Common V2 provider formats and mounts a bounded offline profile. It uses native inode v3 records, one snapshot and subvolume, 4 KiB blocks, 512 KiB buckets, CRC32C metadata, and uncompressed data with the native data checksum option set to none. All storage callbacks go through the host. The installed driver has no external library imports.

- The writer accepts 128 MiB through 2 GiB in whole buckets, with logical sectors through 4 KiB. It requires exclusive, durable write access.
- The available space in the native metadata leaves and data buckets constrains file count and size. Printable ASCII names can span 255 bytes. Writes can span multiple free regions, with 64 physical runs per file. Directory hash collisions are refused. No subdirectory creation, compression, encryption, replication, erasure coding or snapshot management is exposed.
- The module supports create, read, overwrite, truncate, rename, remove, sync, metadata checks, allocation queries, relocation, growth gaps and repair of stale checkpoint copies. Sequential appends can buffer up to 2 MiB until sync, unmount or another operation requires the data.
- Mount checks the complete single-leaf layout. Recognition of other native single-member media does not authorise writing them. Arbitrary packed multi-set namespaces, multi-level trees, unclean foreign journals and foreign-system writes back to this profile remain unqualified.

## Linux-written checkpoints

The read-only path follows leaf roots from a clean checkpoint on the 4 KiB, single-member profile for version 1.3 and the Linux 6.8 upgrade to version 1.4. Mounting reports the on-disk version. Only the original 1.3 profile is writable. It checks the three superblock copies, merges sorted key sets by position and verifies file data against live allocation generations. It accepts flat regular files with direct pointers, complete logical coverage and unambiguous root directory hashes. It refuses ambiguous histories, ranges that require partial overlay, compressed data and multiple replicas. The offline writer and recovery engine retain their original ownership requirements.

## Qualification

[Linux and packaged media tests](https://github.com/Infiltrator-Projects/Filesystem-Bcachefs/actions/runs/52219441620) ran at `e2f2edcef4ec10690c460fbc77677e1415c165a8`. The guest booted Ubuntu kernel 6.8.0-163-generic under QEMU and mounted each provider-created image read-only. The guest compared a 16,515,075-byte binary and a second file at both 512- and 4096-byte logical sectors. Host hashes confirmed unchanged images. The independent tools checked empty and populated disks, plus both full Defragmenter images. The exchange suite also uses a disposable writable copy for a Linux-created file, unmount, native remount and readback by the Common V2 driver on both logical sector sizes.

`make check` runs the provider, format and recovery suites with the pinned Common headers. Four durable barriers, two policies and two sector sizes exercise 16 interruptions. CI repeats the checks under sanitizers and exercises the extracted release package with the production media worker. These tests cover interruption at completed flushes. Torn sectors, physical boot and arbitrary native journal replay remain unverified.

[Manual](docs/Bcachefs.pdf) · [Technical reference](docs/Bcachefs-TECHNICAL-REFERENCE.md) · [Migration status](MIGRATION_STATUS.md) · [Native design](native/filesystems/bcachefs/DESIGN.md)
