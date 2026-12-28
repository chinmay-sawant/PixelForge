# Draft release notes

Draft per version notes for FrameCore milestones v0.1.0 to v0.6.0.
These drafts were prepared 2026-12-28 and are documents only. No
version here is tagged, no commit was created for them, and no draft
is a release history. The repository has no tags. See
`docs/RELEASING.md` for the release gates and the squashed first
commit warning before planning any tag sequence.

Tick counts below were recounted from `plans/phase-*.md` with the
command in `docs/RELEASING.md` step 1 and cross checked against
`plans/README.md`. Recount them again at tag time.

| Version | Milestone phases | Status |
| --- | --- | --- |
| v0.1.0 | Phase 1 foundation (8 of 8), Phase 2 memory (8 of 8) | Code complete, untagged. Draft in `v0.1.0.md`. |
| v0.2.0 | Phase 3 image codecs (10 of 10) | Code complete, untagged. Draft in `v0.2.0.md`. One doc conflict to reconcile (DEFLATE compression wording). |
| v0.3.0 | Phase 4 image processing (12 of 12) | Code complete, untagged. Draft in `v0.3.0.md`. |
| v0.4.0 | Phase 5 SIMD (11 of 11), Phase 6 multithreading (8 of 9) | Partial, untagged. Draft in `v0.4.0.md`. Helgrind tick still open. Do not cut as planned until it closes or a written exception is recorded. |
| v0.5.0 | Phase 7 audio (11 of 11) | Code complete, untagged. Draft in `v0.5.0.md`. Two doc conflicts to reconcile (AAC TNS wording, FLAC encoder comment). |
| v0.6.0 | Phase 8 video (14 of 14) | Code complete per tick list, untagged. Draft in `v0.6.0.md`, marked DRAFT and not complete. Phase 12 baseline consolidation may amend its numbers. One bench crash rerun is still open in the records. |

Later milestones (v0.7.0 to v1.0.0, Phases 9 to 12) have no draft in
this directory. Their status lives in `plans/README.md` and
`docs/RELEASING.md`. Numbers measured for Phase 9 plumbing in
`docs/GPU_BENCH.md` are lavapipe software Vulkan numbers only and are
not quoted in these drafts.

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
