# Releasing FrameCore

This document turns the policy in `docs/VERSIONING.md` into steps for
cutting a release tag such as `v0.2.0`. It does not create a release by
itself. No tag is cut by editing this file.

Read `docs/VERSIONING.md` first for the version scheme, stability rules
and deprecation rules. Read `plans/README.md` for the current phase
status. This file repeats the checks that matter at release time so the
list sits in one place.

## Current state, verified before this document was written

On 2026-12-28 the local tree showed the state below. Recheck it before
any release work. Do not trust this snapshot after new commits land.

- `git log --oneline` fails. The current branch `master` has no commits.
- `git tag -l` prints nothing. There are no tags.
- `git status --short` lists the whole tree as untracked, starting with
  `CMakeLists.txt`, `README.md`, `benchmarks/`, `docs/`, `include/`,
  `plans/`, `src/`, `tests/` and `tools/`.
- `git remote -v` prints nothing. No remote is configured in this clone.
- `CMakeLists.txt` line 4 sets `project(FrameCore VERSION 0.1.0 ...)`.
  That is a planned release number, not a count of finished phases.
  The tree already holds code for later milestones.
- `CHANGELOG.md` at the repository root now holds the work in progress
  under `## [Unreleased]`. There is no dated release section yet.

Consequences follow from those facts. A tag needs a commit to point at.
A GitHub release needs a remote repository that the maintainer can push
to. Until the first commit and the remote exist, steps 5 to 7 below
stop at the gate.

## Prerequisites

- A maintainer with push rights to the remote branch and tag namespace,
  and permission to publish a GitHub release if a GitHub remote exists.
  The local clone today has no remote, so confirm the real remote
  address with the owner before planning a push.
- A clean working tree on the release branch. Run `git status --short`.
  It must print nothing apart from files ignored by `.gitignore`, such
  as the `build/` and `build-*/` directories. Commit or remove/build
  elsewhere any untracked source file first. A release tag must point
  at a commit that contains the whole release.
- The project owner makes the first commit. Repository instructions say
  never commit automatically. An agent or a release checklist must not
  create that first commit on its own. Decide the first commit with the
  owner, then decide how the finished milestones map onto real history.
- The target version `X.Y.Z` decided, and the tag name `vX.Y.Z` formed
  from it. Tags match `project(VERSION ...)` in `CMakeLists.txt`
  exactly, per `docs/VERSIONING.md`.
- The gates at the end of this document read and agreed. In short, no
  performance claim without benchmark numbers, and no tag before the
  first commit exists.

## Milestones and versions

The table maps phases to releases. Phase data comes from the table in
`plans/README.md`. Tick counts were counted by the author of this file
on 2026-12-28 from checkbox lines in `plans/phase-*.md`, using the
command in step 1. Total is 99 of 130 tasks ticked, with 31 open.

| Release | Phases | Tasks ticked on 2026-12-28 | Status on that date |
| --- | --- | --- | --- |
| v0.1.0 | 1 foundation, 2 memory | Phase 1 8/8, Phase 2 8/8. Total 16/16. | Code complete, untagged. |
| v0.2.0 | 3 image codecs | 10/10 | Code complete, untagged. |
| v0.3.0 | 4 image processing | 12/12 | Code complete, untagged. |
| v0.4.0 | 5 SIMD, 6 multithreading | Phase 5 11/11, Phase 6 7/9. Total 18/20. | Partial. Phase 6 still needs the ThreadSanitizer and helgrind clean run, and the thread scaling benchmark. Do not cut v0.4.0 as planned until those ticks close or the maintainer records a written exception. |
| v0.5.0 | 7 audio | 11/11 | Code complete, untagged. |
| v0.6.0 | 8 video | 13/14 | Near done. Open tick is the FFmpeg decode throughput benchmark. |
| v0.7.0 | 9 GPU acceleration | 3/12 | Partial. Ticks cover the device interface, software fallback and build gating. Probe and entry point files exist under `src/gpu/`, but the tick list does not claim working accelerated kernels on hardware. |
| v0.8.0 | 10 API and CLI | 11/11 | Code complete per tick list, untagged. `docs/VERSIONING.md` still calls this milestone planned. Update that table during release preparation, not after a tag. |
| v0.9.0 | 11 security and reliability | 5/12 | Partial. |
| v1.0.0 | 12 benchmarking and release | 0/12 | Not started. Benchmark numbers and the release tasks live here. |

Two warnings belong with this table.

First, `docs/VERSIONING.md` was written earlier and its milestone table
still shows Phases 8, 9, 10 and 11 as planned, and Phase 6 at 4 of 9.
The tick counts above come from the phase files themselves, checked by
grep. Update `docs/VERSIONING.md` and the status paragraph in
`plans/README.md` in the same change set as any count change, before a
tag.

Second, code completion is not a release history. Once a first commit
exists, tagging v0.1.0 through v0.5.0 from one squashed commit would
claim release points that the history does not show. `docs/VERSIONING.md`
raises this point. Decide with the owner before the first commit whether
the first tag names the milestone the tree actually matches, or whether
history will be built phase by phase. Do not backdate tags after the
fact to make a tidy sequence.

## Release steps

Work through the steps in order. Stop at the first failing gate. Fix
the cause, then restart from the step that failed.

### 1. Confirm the planned ticks for the target milestone

Count ticked and open tasks in every phase file for the milestone.

```sh
for f in plans/phase-*.md; do
  printf '%s %s/%s\n' "$f" "$(grep -c '^- \[x\]' "$f")" "$(grep -c '^- \[' "$f")"
done
```

Compare the counts with `plans/README.md`, the status paragraph and the
task total, and with `README.md` status text. Update all three in the
release change set if they disagree.

A milestone is ready when every task for its phases is ticked. If a
task stays open, the maintainer either finishes it, moves it to a later
milestone in the plan files, or records an exception in the changelog
section for this release that names the open tick and the reason. Name
the exception in the release notes too. Do not silently cut a partial
milestone under a complete sounding version.

Known exceptions to watch today:

- v0.4.0 shares Phase 6, at 7 of 9. The open ticks are the
  ThreadSanitizer and helgrind clean run, and the thread scaling
  benchmark.
- v0.6.0 has one open Phase 8 tick, the FFmpeg throughput benchmark.
- Benchmark ticks belong to Phase 12 as well. A release before Phase 12
  normally carries an exception or a deferral note for benchmark ticks
  that name a benchmark harness. It never carries invented numbers.

Also reconcile documentation limits against the code before tagging.
Examples found while writing this document:

- `src/audio/fc_aac.c` header comment and `tests/test_aac_tns.c` show
  inverse TNS code and a TNS fixture test, while
  `docs/MP3_AAC_EVALUATION.md` and the limits paragraph in
  `plans/README.md` describe TNS-active streams as unsupported.
- `include/framecore/fc_flac.h` declares `fc_flac_encode` and
  `fc_flac_encode_file`, while a comment above the decode declarations
  in the same header still ends with the words "No encoder."
- `src/codec/fc_deflate.c` decompresses stored, fixed Huffman and
  dynamic Huffman blocks, while `fc_deflate_compress` in the same file
  and the comment in `include/framecore/fc_deflate.h` emit stored blocks
  only. The PNG encoder uses the stored block path through
  `fc_zlib_compress`.

Search the docs for limits, support claims and version strings that the
code no longer matches. Fix those in their owning files during release
preparation. The changelog is not the place to hide a stale limit.

### 2. Update the changelog

Open `CHANGELOG.md` at the repository root.

Turn the top `## [Unreleased]` section into the release section.

```markdown
## [X.Y.Z] - YYYY-MM-DD
```

Use the real release date. Keep the entry groups in this order where
they apply: Added, Changed, Deprecated, Removed, Fixed, Security. Keep
one entry per change a caller can observe. Name the old API and its
replacement for every Changed, Deprecated and Removed entry. Prefix
breaking changes with `Breaking:` per `docs/VERSIONING.md`.

Leave a fresh empty `## [Unreleased]` section above the new release
section, with the group headings ready for the next change. Replace the
placeholder repository host and path in the link references at the
bottom of `CHANGELOG.md` with the real remote address, and add a
compare link for the new tag.

A release with no changelog section is not ready to tag. That rule is in
`docs/VERSIONING.md` and stands here.

### 3. Bump the version in every hand synced copy

There is no generated version header and no `fc_version()` function in
the public API today. `docs/VERSIONING.md` records that gap and suggests
a generated header as follow-up work. Until that lands, update each copy
by hand in the release commit.

| Place | Location today | What to change |
| --- | --- | --- |
| CMake project version | `CMakeLists.txt` line 4, `VERSION 0.1.0` in `project(FrameCore ...)` | Set to `X.Y.Z`. This is the source of truth. |
| CLI version macro | `tools/fcimg.c` line 28, `#define FCIMG_VERSION "0.1.0"`, with the keep in sync comment on line 27 | Set to `X.Y.Z`. `fcimg version` prints this macro at line 933. |
| README output text | `README.md` line 160, the sentence that `version` prints `fcimg 0.1.0` | Set to `X.Y.Z`. |
| CLI document output text | `docs/CLI.md` line 159, "Print `fcimg 0.1.0` to stdout" | Set to `X.Y.Z`. `docs/VERSIONING.md` does not list this copy. It was found by search while writing this document. |
| Man page | `docs/fcimg.1` line 1 in the `.TH` title line, and line 108 where the `version` command output is described | Set both to `X.Y.Z`, and set the man page date to the release date. |
| ABI document statement | `docs/ABI.md` line 19, "Project version in `CMakeLists.txt`: 0.1.0" | Update to `X.Y.Z`, or reword so it stops naming a fixed version. |
| Versioning policy statement | `docs/VERSIONING.md` lines 13 to 14, "It currently reads 0.1.0" | Update to `X.Y.Z` in the release change set. |

Then search for the old version string and review every hit by eye.
Historical milestone targets in `plans/` and in tables in
`docs/VERSIONING.md` mention versions such as v0.1.0 as plan targets.
Do not blanket replace those. The search proves the hand synced copies
above are done when no hit remains outside recorded history and plan
targets.

```sh
grep -rn "0\.1\.0" CMakeLists.txt README.md docs tools include src tests
```

Replace `0.1.0` in that command with the version you are moving away
from. Build `fcimg` in step 4 and check that `./build/fcimg version`
prints `fcimg X.Y.Z`.

### 4. Run the full verification

Run the plain build first.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DFC_WERROR=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/fcimg version
```

Every test must pass. No known leaks and no sanitizer failures are a
project rule in `plans/README.md`.

`plans/README.md` records a wave 4 plain build with 43 of 44 tests
passing and `fc_mp3` failing after a gapless change to
`src/audio/fc_mp3.c`. That note describes the build it recorded. It is
not a licence to tag with a failing test. Rerun the suite, and clear or
explicitly defer any failure with the owner before tagging. If a failure
stays, the release stops here.

Run the sanitizer builds with the script in `scripts/`.

```sh
bash scripts/run_sanitizers.sh
```

The script builds and tests these configurations, each in its own
`build-san-<name>` directory:

- Plain Debug build, honouring `CC` and `CXX` from the environment.
- AddressSanitizer with UndefinedBehaviorSanitizer, with Clang.
- ThreadSanitizer, with Clang.
- MemorySanitizer, with Clang.

The script skips a Clang configuration when Clang is not installed, and
prints a skipping line. A skip is not a pass. Record each configuration
as passed, failed, or skipped, with the reason for any skip, in the
release commit message or in release notes kept with the tag. A release
that claims a sanitizer run must name the run that actually happened.

MemorySanitizer needs an instrumented libc to mean much, as
`README.md` and the script comment note. Say so when you report it.

The script does not run a standalone LeakSanitizer build. Run that one
too, on Linux, with the commands from the Sanitizers section of
`README.md`.

```sh
cmake -S . -B build-lsan -DCMAKE_BUILD_TYPE=Debug -DFC_SANITIZERS=leak -DFC_WERROR=ON
cmake --build build-lsan --parallel
ctest --test-dir build-lsan --output-on-failure
```

On Linux, AddressSanitizer also includes leak checking. The standalone
leak build is still listed here because `docs/VERSIONING.md` names LSan
in its release checklist, and project rules say no known leaks.

Record the exact commands, the pass or fail result for each
configuration, and any skipped configuration. Keep the record out of
performance claims. Test counts and sanitizer names are verification
facts, not speed numbers.

### 5. Commit the release

Stage only the release change set. That set normally holds the plan
tick and status updates, the changelog split, every version copy in
step 3, and any documentation fixes from step 1. It must not hold build
directories, benchmark output files, or unrelated work in progress.

Check what will go in before committing.

```sh
git status --short
git diff --stat
git diff
```

Use a message in this shape.

```text
Release vX.Y.Z

Phases in this milestone: <phase numbers and names>.
Changelog: added the [X.Y.Z] section dated YYYY-MM-DD.
Verification: plain ctest passed <n>/<n>; sanitizers <list passed,
list skipped with reasons>; fcimg version prints fcimg X.Y.Z.
Performance numbers: none claimed, or benchmark command, machine and
result recorded in <file>.
```

Fill every angle bracket field or delete that field. Do not write
"tests pass" without the configuration or the count behind it.

If this is the first commit in the repository, stop and agree the
commit shape with the owner first. A single first commit that contains
Phases 1 to 11 in part or in whole cannot honestly carry tags for every
finished milestone at once. Pick the version the tree matches, or build
history deliberately. The commit message template above still applies
to the first tagged release commit.

### 6. Tag the release

Tag only after step 5 lands and step 4 passes on that commit. Use an
annotated tag. The tag name matches the CMake version exactly.

```sh
git tag -a vX.Y.Z -m "FrameCore X.Y.Z"
git show vX.Y.Z --stat
git tag -l
```

Confirm the tag points at the release commit from step 5, and that the
commit contains the new changelog section and the bumped version copies
from step 3.

Push the branch and the tag only when a remote exists and the maintainer
intends to publish those refs.

```sh
git remote -v
git push origin <release-branch>
git push origin vX.Y.Z
```

The clone examined for this document has no remote and no commits, so
both push commands fail today. That failure is expected until the owner
creates the first commit and the remote. Do not invent a remote address
in `CHANGELOG.md` link references or in a release note to make the
commands look complete.

### 7. Publish the release notes

If a GitHub remote exists, publish a GitHub release for tag `vX.Y.Z`.
Use only the `## [X.Y.Z]` section from `CHANGELOG.md` as the release
notes body, plus a short link back to `CHANGELOG.md` and to
`docs/VERSIONING.md`.

Do not copy the Unreleased section into the notes. Do not add claims
that the changelog section does not make.

No performance claim goes in the notes without benchmark numbers behind
it. See the gates below. For early 0.x tags the safe default is no
performance number at all, because benchmarking belongs to Phase 12 at
project end and its harness ticks are still open.

State known limits that a user of this specific tag will hit, when the
changelog records them. Examples from the current Unreleased text
include stored block DEFLATE compression, unsupported Adam7 PNG and
progressive JPEG, ADTS LC only AAC, intra only H.264 decoding, and GPU
probes with CPU fallback. Copy the limit as written for the tagged
tree. Do not soften a limit in the notes when the changelog keeps it.

### 8. Start the next Unreleased section

Step 2 already leaves a fresh empty `## [Unreleased]` section above the
released section in the tagged tree. Confirm it survived the tag.

```sh
git show vX.Y.Z:CHANGELOG.md | head -40
```

New work after the tag goes under that Unreleased section. Do not edit
the released `[X.Y.Z]` section to add later work. Corrections to a
released section need a new patch release entry that says what changed,
or an errata note that the maintainer agrees to publish.

Tick the Phase 12 release tasks that this tag completes, in
`plans/phase-12-benchmarking-release.md`, and update the counts in
`plans/README.md` and `README.md`. Leave the CMake version at `X.Y.Z`
until preparation for the next release begins, unless the maintainer
decides on a development version policy and writes it into
`docs/VERSIONING.md` first.

## Gates

These gates apply to every step above. A failed gate stops the release.

No performance claim without benchmark numbers. Project rules in
`plans/README.md` and the checklist in `docs/VERSIONING.md` both require
a reproducible benchmark behind any performance claim, with the command
and the machine recorded. Benchmarking happens at project end under
Phase 12. Release notes for early 0.x tags must not contain performance
numbers, speedup percentages, or comparisons against FFmpeg, stb_image,
Go or Rust code. The presence of `benchmarks/bench.c`,
`benchmarks/bench_simd.c` or `benchmarks/RESULTS.md` in the tree does
not by itself close the Phase 12 harness ticks. Read `benchmarks/RESULTS.md`
and its caveats before quoting any figure from it, rerun the command on
the recorded kind of machine, and record the new run. When in doubt,
claim nothing about speed.

No tag before the first commit exists. Today the repository has zero
commits, zero tags, and every file untracked. The first commit decision
belongs to the user and project owner. No agent, script or checklist in
this document makes that commit. After the first commit, a tag names a
real commit in that history, or step 6 cannot run.

No tag from a dirty tree. `git status --short` must be clean apart from
ignored build output at the moment of the release commit. A tag that
points at a commit missing untracked release files misleads everyone
who checks out the tag.

No tag with a failing required test. Plain ctest must pass in full.
Sanitizer configurations that the release claims must have run and
passed. Skipped configurations get named as skipped, in the commit
message and in any release record the maintainer keeps.

No version mismatch. Every hand synced copy in step 3 must read the
same `X.Y.Z`, and `fcimg version` must print that string from a fresh
build. Search for the old version string and review each remaining hit
as history or update it.

No changelog, no tag. The `[X.Y.Z]` section, dated and grouped per
Keep a Changelog, must exist in the tagged commit.

Breaking changes, deprecations and removals get named changelog entries
with the replacement where one exists, per `docs/VERSIONING.md`. In 0.x
a breaking change takes a MINOR bump. From v1.0.0 it takes a MAJOR bump.
Do not hide a breaking change inside an Added entry.

No new mandatory external multimedia dependency in the core library as
a side effect of a release change. That is a project rule in
`plans/README.md`. GPU probe code behind `FC_ENABLE_GPU` loads libraries
at runtime today and keeps the core build free of a link time multimedia
dependency. Keep it that way unless the owner changes the rule in the
plan files first.

## Rollback and hotfixes

A published tag is a public promise about one commit. Do not move a
published annotated tag to a different commit, and do not force push a
replacement tag over it. Anyone who fetched the old tag keeps a
different object with the same name otherwise.

If the mistake is found before the tag is pushed, delete the local tag,
fix the release commit, and tag again.

```sh
git tag -d vX.Y.Z
```

Fix the cause in a new commit or an amended release commit that has not
been pushed, rerun step 4 in full, then repeat steps 5 and 6. Confirm
with `git show vX.Y.Z` that the new tag points where you expect.

If the mistake is found after the tag is pushed or a GitHub release is
published, cut a patch release instead. Announce the problem in the
release notes of the bad release if the host allows editing them, mark
that release as withdrawn or superseded in plain words, and point
readers at the fixed patch tag. Keep the bad tag in place for the
record unless the owner decides to remove the GitHub release itself.
Removing a release on the host is a maintainer decision, not a script
step.

For a hotfix, branch from the bad tag, fix on that branch, and bump the
patch version in every copy from step 3.

```sh
git switch -c hotfix/vX.Y.Z+1 vX.Y.Z
```

Add a Fixed or Security entry under a new `[X.Y.(Z+1)]` section in
`CHANGELOG.md`. Do not rewrite the bad release section to pretend the
hotfix was always there. Rerun the plain build and the sanitizer builds
for the configurations the hotfix touches, at minimum the plain ctest
run and ASan with UBSan. Commit with the template in step 5, adjusted
for a patch release. Tag `vX.Y.(Z+1)` with an annotated tag, push branch
and tag, and publish notes copied from the new patch section only.

If only the version bump is wrong and no tag exists yet, revert the
release commit or fix the version copies in a follow-up commit before
tagging. Do not tag first and sort the version string out afterwards.
The tag name and `project(VERSION ...)` must match at the tagged commit.

## Records to keep with a release

Keep these facts with the tag, in the commit message from step 5, in
the GitHub release notes, or in a maintainer note linked from the
release. The list is a record of what was checked, not a new document
format.

- Target version and tag name.
- Phase tick counts from step 1, and any exception recorded for an open
  tick.
- Plain build result and ctest count, with the compiler and build type.
- Sanitizer configurations run, with pass, fail, or skip for each one.
- The `fcimg version` output from the verification build.
- A statement that no performance number is claimed, or the benchmark
  command, machine, date and result behind any number that is claimed.
- Known limits copied from the changelog section for that tag.

End of release procedure. The next change after a tag starts in
`CHANGELOG.md` under `[Unreleased]`.
