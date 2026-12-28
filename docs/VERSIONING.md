# Versioning and deprecation policy

FrameCore uses Semantic Versioning 2.0, adapted for a project that is still
in 0.x. This document records the current version, the release milestones in
`plans/README.md`, and the rules for breaking changes and deprecations.

`docs/ABI.md` records the ABI freeze from the wave-4 audit on 2026-12-28.
Where this policy talks about the stable ABI at 1.0, it refers to the rules
that document states. The 0.x rules below stand on their own until then.

## Current version

The source of truth is `project(VERSION ...)` in `CMakeLists.txt`. It currently
reads 0.1.0.

Two other places state a version today, and neither reads it from CMake:

- `tools/fcimg.c` defines `FCIMG_VERSION "0.1.0"` with a comment telling the
  reader to keep it in sync with `CMakeLists.txt`. `fcimg version` prints
  `fcimg 0.1.0` from that macro. It matches CMake today, by hand.
- `README.md` says the `version` command prints `fcimg 0.1.0`.

There is no version header and no version function in the public API. A search
of `include/` and `src/` for `FC_VERSION` and `fc_version` finds nothing. A
caller cannot ask the library for its version at runtime.

Follow-up work (not done here) should add that API and remove the hand
synchronised copies. The shape to aim for is a generated header, for example
`fc_version.h`, produced from the CMake version with `FC_VERSION_MAJOR`,
`FC_VERSION_MINOR`, `FC_VERSION_PATCH` and `FC_VERSION_STRING`, plus an
`fc_version()` function that returns the same string. `fcimg version` should
print from that header. Until that lands, every version bump has to update
`CMakeLists.txt`, `tools/fcimg.c` and the sentence in `README.md` together,
and the release checklist below includes a search to prove nothing was missed.

Note the gap this creates. Code already covers milestones past v0.1.0 (see
below), but CMake still says 0.1.0. It is a planned release number, not a
record of how much code exists.

## Release milestones

The table below reproduces the milestone column from `plans/README.md`.
Task counts were counted on 2026-12-28 from the checkbox lines in
`plans/phase-*.md` (110 of 130 ticked, matching `plans/README.md`), and the
status text follows the status notes in the same file.

| Phase | Release | Status |
| --- | --- | --- |
| 1 foundation | v0.1.0 | code complete (8 of 8 tasks), untagged |
| 2 memory | v0.1.0 | code complete (8 of 8), untagged |
| 3 image codecs | v0.2.0 | code complete (10 of 10), untagged |
| 4 image processing | v0.3.0 | code complete (12 of 12), untagged |
| 5 SIMD | v0.4.0 | code complete (11 of 11), untagged |
| 6 multithreading | v0.4.0 | partly done (8 of 9): the ThreadSanitizer and helgrind clean run is still open |
| 7 audio | v0.5.0 | code complete (11 of 11), untagged |
| 8 video | v0.6.0 | code complete (14 of 14), untagged |
| 9 GPU acceleration | v0.7.0 | partly done (6 of 12): Vulkan compute verified on Lavapipe; the Metal, D3D12, VA-API, D3D11VA, VideoToolbox and MediaCodec implementations remain compile-checked or probed only |
| 10 API and CLI | v0.8.0 | code complete (11 of 11), untagged |
| 11 security and reliability | v0.9.0 | partly done (10 of 12): a full-tree static-analysis zero-warning record and the external pre-1.0 review are still open |
| 12 benchmarking and release | v1.0.0 | preparation started (1 of 12), untagged |

Nothing is tagged yet (`git tag -l` lists nothing, checked on 2026-12-28).
The history that exists is two squashed wave snapshots, `dfae19b` (phases 1
to 11, 105 of 130 tasks) and `5058e92` (wave 6, 110 of 130), not
per-milestone release commits. So the completed milestones above have code
and ticks behind them but no tag. v0.4.0 cannot be cut as planned until
Phase 6 finishes (8 of 9 tasks), since Phase 6 shares that milestone with
Phase 5.

Tagging those milestones after the fact needs care. The completed phases
can be tagged in order only if the history is built to match. Cutting
v0.1.0 to v0.5.0 tags from the squashed wave snapshots would claim a release
history that never happened. Decide that with the owner before the first
tag, not after.

## Scheme

Versions are `MAJOR.MINOR.PATCH`.

- PATCH bump. Compatible fixes only. Bug fixes, documentation fixes and
  internal changes with no observable API change.
- MINOR bump. New features. In 0.x this also carries breaking changes, because
  0.x makes no stability promise yet. From v1.0.0 on, MINOR carries only
  backward compatible features.
- MAJOR bump. Breaking changes from v1.0.0 on. In 0.x the MAJOR number stays
  0, so a breaking change moves MINOR instead.

Pre-release suffixes and build metadata follow SemVer 2.0 where they are
needed. Tags use the form `vX.Y.Z` and match `project(VERSION ...)` exactly.

## Stability guarantees

In 0.x the API may change. A breaking change needs a MINOR bump and a
changelog entry that names what broke and what to use instead. Compatibility
with an earlier 0.x release is best effort, not a promise.

At v1.0.0 the public C ABI becomes stable under the rules in `docs/ABI.md`
(Phase 10, task 1 in `plans/phase-10-api-cli.md`). From then on, a MINOR or
PATCH release must not break the ABI. Breaking changes wait for a MAJOR bump.
The ABI document is the authority on the details. This policy only fixes
which bump a change needs.

### What counts as breaking

- Removing or renaming a public function, macro, type, header or enum value.
- Renumbering an enum value, or removing one. The precedent in the code is
  `include/framecore/fc_error.h`, where `fc_status_t` values carry explicit
  numbers from `FC_OK = 0` down to `FC_ERR_CANCELED = -11`. New values append
  at the end with the next number. Nothing already published changes value.
- Changing a function signature. Return type, parameter types or count,
  ownership of returned memory, or who frees what.
- Changing a public struct. Reordering fields, inserting a field, removing a
  field, or changing a field type all break the layout callers compiled
  against.
- Changing observable semantics. Output pixels, samples, error codes for a
  given input, defaults, or accepted input range.
- Changing the meaning of a version, status or format constant.

Adding a new function, a new header, or a new enum value appended at the end
is not breaking. Neither is a bug fix that makes the code match its
documented behaviour.

Semantics changes deserve a note of their own, because they break callers
without touching any signature. Saturation is the recorded example.
`plans/README.md` states that saturation on RGB24 and RGBA32 now uses BT.601
luma-blend semantics, while other formats keep the HSV path. The function
names did not change. The output did. Under this policy that change needs a
MINOR bump and a changelog entry in 0.x, and a MAJOR bump at v1.0.0 or later.
Anyone writing a semantics change should expect the same treatment.

## Deprecation

A deprecated API stays working for a set period before removal.

1. Mark it deprecated in its header comment. State the version that
   deprecated it, the replacement to use, and the earliest version that may
   remove it. Add a changelog entry under Deprecated.
2. Keep it functional until removal. Tests for it keep passing in the
   meantime.
3. Remove it only in a MINOR bump while in 0.x, or a MAJOR bump from v1.0.0
   on. Never remove in a PATCH release.

The waiting period is at least one MINOR release in 0.x, and at least two
MINOR releases from v1.0.0 on.

For naming, give the replacement a new name that says what it does. If the
old spelling must stay as a wrapper while the new spelling takes a cleaner
name, suffix the wrapper with `_DEPRECATED` (for example
`fc_old_name_DEPRECATED`) so a search for `_DEPRECATED` finds every remaining
use. Do not suffix the replacement.

Deprecate when a replacement exists and the old form is misleading, unsafe,
or blocks a fix. Do not deprecate APIs that still work as documented just to
tidy the header list. A deprecation with no replacement needs a changelog
entry saying so, in plain terms.

## Changelog

This repository has no changelog yet. This policy recommends adding
`CHANGELOG.md` at the repository root in a follow-up task. It is not created
here.

Format for that follow-up:

- Title `# Changelog`, newest release first.
- `## [Unreleased]` at the top for work in progress.
- One section per release, `## [X.Y.Z] - YYYY-MM-DD`, matching the git tag.
- Groups under each release, in this order where they apply. Added, Changed,
  Deprecated, Removed, Fixed, Security.
- One entry per change a caller can observe. Name the old API and its
  replacement for every Changed, Deprecated and Removed entry.
- Breaking changes get a `Breaking:` prefix on the entry so a reader can
  find them without reading the whole release.

Write the entry in the same commit or change set as the code change. A
release with no changelog section is not ready to tag.

## Release checklist

Sketch for cutting `vX.Y.Z`. The project rules in `plans/README.md` apply to
every item.

1. Bump `project(VERSION ...)` in `CMakeLists.txt` to X.Y.Z.
2. Update every other copy of the version. Today that is `FCIMG_VERSION` in
   `tools/fcimg.c` and the `version` sentence in `README.md`. Once a version
   API exists, check that the header and `fcimg` agree instead. Search the
   tree for the old version string before tagging.
3. Tick the tasks for the phases in this milestone in `plans/`, and update
   the status paragraph and task count in `plans/README.md` and `README.md`.
4. Write the `CHANGELOG.md` section for X.Y.Z, including every breaking
   change, deprecation and removal since the last tag.
5. Run the full test suite and the sanitizer builds used in
   `plans/README.md` (ASan with UBSan, TSan, MSan, LSan) with no failures
   and no known leaks.
6. Check performance claims. No claim goes in release notes, `README.md` or
   docs without a reproducible benchmark behind it, with the command and
   machine recorded. Benchmarking is scheduled at project end under Phase
   12, so most releases should make no performance claim at all.
7. Tag the release as `vX.Y.Z`.

Step 7 still needs a release commit to point at: the commits that exist are
squashed wave snapshots, and no tag has been cut. The first release task is
deciding with the owner how the finished milestones map onto real history,
then making the release commit for the first tag.
