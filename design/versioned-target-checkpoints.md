# Checkpointing overlapping color targets

Two render passes can use overlapping guest bytes with different image layouts. Each pass may need the pixels of an earlier image. A CPU read through any alias has to observe all newer writes in order, including commits to padding from an earlier release.

The renderer gives each connected group a single lease. All planes are active and dirty. The chronological ranks form the sequence 1 through N for at least two planes. Sorting the byte intervals by address must give a strictly overlapping chain whose union exactly matches the lease. Touching endpoints alone do not establish overlap. The whole union must fit in one contiguous read-write guest region and be at most 32 MiB. The aligned staging sizes of all images in one group must sum to at most 128 MiB.

## Process checkpoints

The optional `MRS8` marker wraps the same inner pipeline schema and 64 target slots as `MRS7`. Each present target adds a 32-bit rank after its active flag. A zero rank keeps ordinary ownership. A positive rank is followed by two 64-bit fields for the union's guest CPU address and byte length. The first target in table order for that union carries the normal lease record. Later members name the same range. Every member carries its own image layout and tightly packed pixels. Table order has no effect on chronological order.

The reader reconnects the saved page hold once. A storage buffer, release journal or unrelated target cannot reuse its identity. A snapshot uses private transfers and retains pending display receipts and deferred writes. Saving with no composite targets uses the original wire format.

## Single submissions

[Submission replay](submissions.md) uses version 8 when the capture selects a composite. It always uses the chained stream. Each producer record adds a 32-bit version count. For a positive count the parent record describes the entire union with zero registration, zero image fields and the dirty flag set. The following 44-byte plane descriptions are in chronological order. Active versions use the same checks as process checkpoints.

The guest pages contain the prior bytes overlaid with visible texels from oldest to newest. After the page stream, the capture stores each version's packed pixels in producer and rank order, including pixels hidden by a later image. Import checks that replaying the versions reproduces the projected bytes. If the decoder reads even one byte through a CPU alias, that producer retires for the preview. Otherwise GPU replay restores all of its images on a shared lease.

The Linux tests `render_checkpoint` and `large_submission` cover overlapping planes, an alias, row padding, pending releases, byte-exact resaves and altered records with valid stream checksums.
