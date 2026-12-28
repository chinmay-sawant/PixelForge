# Draft release notes

Per-version notes for FrameCore milestones v0.1.0 to v1.0.0.
Snapshot tags v0.1.0, v0.2.0, v0.3.0, v0.4.0, v0.5.0, v0.6.0, v0.8.0
and v0.9.0 were cut and pushed on 2026-12-28, all pointing at the
wave-8 snapshot commit 4ceb626 (history is squashed snapshots, so
each tag's tree also contains later milestones; see the snapshot
note in each finalized file). v0.7.0 and v1.0.0 remain untagged
drafts (v0.7.0: GPU backends lack target-hardware runtime evidence;
v1.0.0: production-ready criteria not met). See `docs/RELEASING.md`
for the release gates.

Tick counts below were recounted from `plans/phase-*.md` with the
command in `docs/RELEASING.md` step 1 and cross checked against
`plans/README.md`. Recount them again at tag time.

| Version | Milestone phases | Status |
| --- | --- | --- |
| v0.1.0 | Phase 1 foundation (8 of 8), Phase 2 memory (8 of 8) | Tagged snapshot 2026-12-28 at 4ceb626. Finalized in `v0.1.0.md`. |
| v0.2.0 | Phase 3 image codecs (10 of 10) | Tagged snapshot 2026-12-28 at 4ceb626. Finalized in `v0.2.0.md` (DEFLATE wording reconciled to LZ77 fixed-Huffman). |
| v0.3.0 | Phase 4 image processing (12 of 12) | Tagged snapshot 2026-12-28 at 4ceb626. Finalized in `v0.3.0.md`. |
| v0.4.0 | Phase 5 SIMD (11 of 11), Phase 6 multithreading (8 of 9) | Tagged snapshot 2026-12-28 at 4ceb626. Finalized in `v0.4.0.md`. Phase 6 helgrind item remains open (tool broken on dev host; see docs/HELGRIND.md). |
| v0.5.0 | Phase 7 audio (11 of 11) | Tagged snapshot 2026-12-28 at 4ceb626. Finalized in `v0.5.0.md` (AAC TNS and FLAC encoder wording reconciled). |
| v0.6.0 | Phase 8 video (14 of 14) | Tagged snapshot 2026-12-28 at 4ceb626. Finalized in `v0.6.0.md` after the deblocking-fixture rerun passed. |

Later milestones: v0.7.0 draft in `v0.7.0.md` (untagged: six GPU
backends lack target-hardware runtime evidence); v0.8.0 and v0.9.0
tagged snapshots at 4ceb626 (finalized in their files); v1.0.0 draft
in `v1.0.0.md` (untagged: production-ready criteria not yet met, see
its Release blockers section). Numbers measured for Phase 9
plumbing in `docs/GPU_BENCH.md` are lavapipe software Vulkan numbers
only and are not quoted in these drafts as GPU performance.

## How to finalize at tag time

Work through `docs/RELEASING.md` in order. This section is a pointer
list, not a replacement for it.

1. Recount ticks for the target milestone and reconcile every doc
   conflict named in the draft for that version, in the owning files.
   The known conflicts today are DEFLATE compression wording
   (`fc_deflate.h` against `src/codec/fc_deflate.c`), AAC TNS wording
   (`plans/phase-07-audio.md` and `docs/MP3_AAC_EVALUATION.md` against
   `plans/README.md` and `tests/test_aac_tns.c`), the FLAC encoder
   comment (`include/framecore/fc_flac.h`), and the H.264 deblocking
   comment (`include/framecore/fc_h264.h`). If a tick stays open,
   finish it, move it in the plan files, or record a named exception
   in the changelog section and the notes. For v0.4.0 that means the
   helgrind tick or a written exception. For v0.6.0 that means the
   deblocking fixture crash rerun and the Phase 12 baseline decision.
2. Copy the draft body for that version into `CHANGELOG.md` as a new
   dated section `## [X.Y.Z] - YYYY-MM-DD`, using the real release
   date. Keep the group order Added, Changed, Deprecated, Removed,
   Fixed, Security where they apply. Prefix breaking changes with
   `Breaking:`. Leave a fresh empty `## [Unreleased]` section above
   it. Remove draft status lines, preparation notes, and any perf
   number that Phase 12 has not consolidated. A perf number may stay
   only with its benchmark command, machine, and date recorded, per
   the gates in `docs/RELEASING.md`.
3. Bump every hand synced version copy listed in `docs/RELEASING.md`
   step 3 so `project(VERSION ...)`, the tag name `vX.Y.Z`, and
   `fcimg version` agree. Search for the old version string and
   review every remaining hit by eye.
4. Run the full verification from `docs/RELEASING.md` step 4 on the
   release commit candidate. Plain ctest must pass in full.
   Record each sanitizer configuration as passed, failed, or skipped
   with the skip reason. A skip is not a pass.
5. Commit the release change set, then cut an annotated tag matching
   the CMake version exactly, per `docs/RELEASING.md` steps 5 and 6.
   Push only when a remote exists and the maintainer intends to
   publish. Do not invent a remote address.
6. Publish notes copied from the changelog section for that tag only,
   per `docs/RELEASING.md` step 7. Do not copy the Unreleased section.
   Do not add claims the changelog section does not make.
7. Add compare links in `CHANGELOG.md`. Replace the placeholder
   `REPOSITORY_HOST` and `REPOSITORY_PATH` with the real remote when
   one is confirmed by the owner. First release form:
   `[0.1.0]: https://REPOSITORY_HOST/REPOSITORY_PATH/compare/ROOT...v0.1.0`
   and `[Unreleased]: https://REPOSITORY_HOST/REPOSITORY_PATH/compare/v0.1.0...HEAD`.
   After a second release exists, point each older version link at
   the previous tag: `[X.Y.Z]: .../compare/vPREV...vX.Y.Z`.
8. After the tag, confirm the fresh Unreleased section survived in
   the tagged tree, per `docs/RELEASING.md` step 8. Do not edit the
   released section to add later work.
