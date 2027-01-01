# Filesystem-NILFS2

## Offline engineering handbook

The [NILFS2 handbook](docs/NILFS2.pdf) explores **Checkpoints and virtual block translation**. Its 36 pages include a worked image, annotated source, field tables, I/O traces, recovery exercises and a linked index.

The lab pins the provider source at [429f9431b401](https://github.com/Infiltrator-Projects/Filesystem-NILFS2/tree/429f9431b401cc430b0080e0ee48487d3afdde95). It exercises the stated geometry. The project’s qualification limits still apply.

Save the original PDF and extract the attached `workshop.zip`. With the Linux development tools listed in the lab, run these commands from the checkout root using a fresh study directory.

```sh
mkdir study
pdfdetach -save 1 -o study/workshop.zip docs/NILFS2.pdf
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
- Qualification must include original-system interoperability on genuine hardware or an authentic original OS running in emulation/virtualisation, including both media origins, native limits and variants, and applicable native recovery/maintenance. Record OS/version, exact source revision, geometry, operations, evidence and limitations. Modern-tool exchange, internal tests, packaging, and publication are separate evidence; none alone establishes original-system parity. Never weaken tests or report unsupported operations as successful.
- Treat any discovered incompatibility as a defect, even after a stable release. Keep implementation completion, original-system interoperability and release status distinct; explicitly record unverified scope and do not claim full compatibility before it is demonstrated.


Read-only BOOT sessions can open a stable, clean image without requesting the writer’s exclusive lock. All updates still require exclusive access and durable writes. A shared read-only session does not coordinate with an external writer.

The single Common V2 module supports offline formatting, creation, read, write, rename, removal, truncation, allocation and extent maps, check, checkpoint-copy repair, sync and relocation. The freestanding build uses only host callbacks. The Linux driver, mkfs.nilfs2 and the Defragmenter worker run as independent test programs.

### Writable scope

Use an exclusive durable host for updates. The formatter supports 256 MiB through 2 GiB in 4096-byte blocks. The offline writer validates the full current metadata layout against the on-disk checkpoint before use. Root entries use a shared directory block and a growing native inode file. Printable ASCII names may occupy 255 bytes. Up to 128 physical runs per file and 98,303 live data blocks are represented. A write can use multiple segments under a single checkpoint. Contiguous relocation still needs a single segment with enough free space for both summary and payload. A 2 GiB volume uses 64 MiB segments. Exhausted metadata, segment or checkpoint capacity returns an error. This implementation retains the latest checkpoint only. Foreign clean nested and sparse media remain on the bounded exclusive read-only path.

Aligned appends can be buffered up to 2 MiB. Check the return from sync or unmount for deferred failures. Files use direct maps and native B-trees, with virtual block numbers resolved through the DAT. Segments are reclaimed when no live file points into them. The module reserves separate checkpoint segments and clean space. The allocation map counts usable append space, including tails. Native superblock free counts follow whole clean segments.

Each update persists data, the alternate checkpoint, the primary superblock and the backup in order. If the primary is one checkpoint ahead, recovery verifies the live state again before refreshing the stale backup. Other damage is rejected. Tests inject errors at the four flush boundaries under both relocation policies on both transfer sizes. They do not simulate torn sectors. Native snapshots, concurrent mounts with another writer, general log replay, arbitrary foreign-media updates, background cleaning and physical BOOT remain unqualified.

[Manual](docs/NILFS2.pdf) · [Technical reference](docs/NILFS2-TECHNICAL-REFERENCE.md) · [Migration status](MIGRATION_STATUS.md) · [Native design](native/filesystems/nilfs2/DESIGN.md) · [Common V2](https://github.com/Infiltrator-Projects/Libraries)

The CI populated-media gate now requires an independently created, cleanly unmounted NILFS2 image, with a multi-block random file, nested file and sparse file. The reference driver is exclusively a test-image producer; the Common V2 module uses only raw host I/O and must reproduce the exported bytes without changing the image. Missing reference-driver support is a qualification failure, not a skipped pass.

### Independent root checks

A newly formatted root can be empty or contain a zero-byte `.nilfs` file, depending on the formatter. The default test requires the latter. For an image independently verified to have an empty root, run `build/test_nilfs2 ./build/NILFS2.so image.nilfs2 --empty-root`. This requires immediate end of directory and a missing `.nilfs`. The populated image test still requires the original multi-block payload, nested file and sparse file.
