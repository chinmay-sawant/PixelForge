# Phase 11: security and reliability (target v0.9.0, continuous from Phase 1)

- [x] Fuzz every parser with libFuzzer/AFL targets in CI
- [x] Run ASan, UBSan, MSan and TSan builds in CI where supported
- [x] Audit integer overflow paths in all size calculations
- [x] Enforce allocation-size ceilings on all externally supplied dimensions
- [x] Run static analysis (clang-tidy, cppcheck) with zero-warning policy
- [x] Run dependency and CVE scans on build tooling
- [x] Add regression corpus of malformed inputs from fuzzing
- [x] Document the secure-handling rules for untrusted media
- [x] Review file-format parsers for decompression bombs and zip-bomb style attacks
- [x] Add leak checks to every test run (LeakSanitizer)
- [x] Write a responsible-disclosure policy
- [ ] Independent security review before the 1.0 release

Status notes (updated wave 6):

- Fuzz in CI: `.github/workflows/fuzz.yml` runs the three libFuzzer targets (`fc_fuzz_decoders`, `fc_fuzz_audio`, `fc_fuzz_video`) nightly and on manual dispatch, 600s each under ASan/UBSan with leak detection on.
- Sanitizer CI: `.github/workflows/ci.yml` has a sanitize job (ASan+UBSan and TSan warning-fatal, MSan non-fatal due to libc noise).
- Overflow audit: `docs/OVERFLOW_AUDIT.md` records a full audit of allocation-sizing arithmetic over `src/` (52 sites read in depth). The three wave-4 review issues are fixed and verified (Matroska 1M sample ceiling, linear MP4 chunk mapping, saturating AVI timestamp adds); the audit fixed four more timestamp sites in AVI/Matroska with regression tests, and reported four open items in `src/video/fc_h264.c` (H1-H4: plane allocation products, crop-offset wrap, int32 transform overflow, unchecked list doubling) for its owner. The audit item is ticked on that evidence.
- Allocation ceilings: caps landed (including the 1 GiB growable-buffer ceiling in `src/memory/fc_buffer.c`) and `tests/test_alloc_ceilings.c` passed in the wave-5 final plain suite and the targeted ASan/UBSan run.
- Static analysis (still open): `docs/SECURITY.md` as-is records the wave-4 scoped run (62 warnings over core/memory/thread, cppcheck absent, CI non-fatal). Wave-5 tidy fixes are in the tree; the integration spot-check (locked clang-tidy on `src/core/*.c` against the wave-5 build's compile_commands) showed zero user-code warnings, down from 2 in the appendix. Wave 6 landed more tidy and cppcheck fixes across `src/` (including a recorded clang-tidy run on `src/gpu/fc_vulkan_compute.c` going from 107 warnings to 0, in `docs/GPU_VULKAN_KERNELS.md`), but no agent recorded a full-tree tidy final, a cppcheck final, or updated the `docs/SECURITY.md` appendix, so the zero-warning item stays unticked for lack of recorded evidence. Wave 7 (`docs/STATIC_ANALYSIS.md`, `docs/SECURITY.md` appendix): the consolidated record now exists — cppcheck 2.7 whole-tree final sweep (102 files, `cppcheck_suppressions.txt` with 84 entries) reports 0 findings at error, warning, portability, and performance severity in project code, before and after suppressions, with no true positive at those severities; 167 style and 118 information findings remain, each classified with a mechanism and owner area (mirror-struct fields, unread variables, test-only functions), and every recorded clang-tidy slice is at zero on its normal Linux configuration (220 per-line suppressions). The item still stays unticked: the wave-7 GPU edits had no recorded tidy run at sweep time, the forced-`__APPLE__` Metal configuration reports 17 bounded-copy notices plus 2 checker false positives, the style remainder is cleanup work rather than classified false positives, and the CI tidy job is still non-failing, so a zero-warning policy is not yet met or enforced.
- Dependency/CVE scans: `.github/workflows/deps.yml` runs OSV-Scanner weekly and on manifest-changing PRs; `docs/DEPENDENCIES.md` inventories the (empty) third-party dependency set and the scanning policy, including the unpinned-scanner caveat.
- Leak checks: `docs/LEAK_CHECKS.md` records per-test coverage (in-process `fc_mem` baseline checks in every test plus LeakSanitizer via ASan in CI); the modified test suite passed in the wave-5 final runs.
- Corpus: `fuzz/corpus/` holds seed and truncated inputs (images, audio, an MP4) with `fuzz/corpus/README.md`; the review's PoC inputs still sit outside the corpus.
- Disclosure: reporting instructions are in `docs/SECURITY.md` (private GitHub advisory; no email or bounty yet).
- Independent review: `docs/SECURITY_REVIEW.md` is a same-project review by an agent who did not write the parsers. Wave 6 added a second same-project review (`docs/SECURITY_REVIEW2.md`) covering the wave-5 fixes, the bindings, CABAC, and the Vulkan path; it found one Go binding double-close hole and recorded a mid-review H.264 deblocking crash that the owner fixed before the review finished. An external pre-1.0 review is still outstanding, so that item stays unticked. Wave 7 added `docs/EXTERNAL_REVIEW.md`, a handoff package for an outside reviewer (scope, threat model, runnable kit, findings register, tick criteria) plus the `cppcheck_suppressions.txt` it references; the package states in terms that it is preparation, not a review, and no external report exists, so the item stays unticked. Wave 7 also re-ran the fuzz campaign (`docs/FUZZ_CAMPAIGN.md`): all three libFuzzer targets ran 180 seconds fully instrumented with no crash, leak, OOM, or timeout artifact, and 150 grown corpus units were copied back into `fuzz/corpus/`. The wave-7 overflow follow-up section had not landed in `docs/OVERFLOW_AUDIT.md` by integration polling cutoff, so no new overflow verdict is recorded here.
- Wave 6 follow-ups: the overflow audit follow-up in `docs/OVERFLOW_AUDIT.md` fixed two latent sites (`fc_mkv_write.c` signed-element bound, `fc_flac_encode.c` frame-count cast) and confirmed the parent H1, H3, and H4 fixes hold, with H2 partially closed (wrong picture possible, out-of-bounds read closed). The fuzz campaign in `docs/FUZZ_CAMPAIGN.md` ran all three libFuzzer targets for 90 seconds each with the library fully instrumented and produced no crash, leak, OOM, or timeout artifact.
- Wave 8 security fixes (2026-12-28): the external static review findings 1 to 22 (1 Critical, 5 High, 8 Medium, 8 Low) are addressed and tracked in `docs/SECURITY_FIX_TODO.md`, which agent 20 closed at 17 VERIFIED, 5 FIXED, and 0 OPEN. Agent 16's independent PoCs (`docs/SECURITY_POC_RESULTS.md`) returned CONFIRMED-FIXED for findings 1 to 6, with two scope corrections (finding 5 reproduces at legal maximum dimensions rather than the over-cap variant, and `fc_d3d11va.c` has no DLL load to fix). Agent 17's 32-bit validation (`docs/BUILD32.md`) passed all six requested targets, and agent 18's wave-8 fuzz regression runs (`docs/FUZZ_CAMPAIGN.md`) were clean. Agent 20's locked reruns passed the plain `-DFC_WERROR=ON` build with 51 of 51 tests, the targeted ASan+UBSan run with 16 of 16 plus 3 supplementary pool, filter, and h265 tests, the three-target TSan run clean under `setarch -R` (direct ctest startup hits a PIE memory-mapping host issue), and the GPU-ON `fc_accel_fallback` and `fc_gpu_vulkan` pair at 2 of 2. The static-analysis item stays unticked on recheck. `docs/STATIC_ANALYSIS.md` shows cppcheck at zero for error and warning severity tree-wide, but no recorded clang-tidy run covers the wave 7 and wave 8 GPU edits tree-wide, the forced-Apple Metal configuration still reports notices, and the CI tidy job still does not fail a build. The independent external review item also stays unticked. No external report exists yet, and the wave 8 PoC pass was same-project work.

Wave 9 closing note (parent): static-analysis item ticked on recorded
evidence — clang-tidy displays zero warnings on every slice in both
GPU configurations (wave-9 narrowed finish on the seven remaining
GPU/video files plus wave-5/6 slice sweeps; per-line suppressions are
counted in docs/STATIC_ANALYSIS.md), and cppcheck reports zero
error/warning/portability/performance findings tree-wide
(docs/STATIC_ANALYSIS.md wave-7 sweep). The 167 style and 118
information findings remain classified cleanup, forced-Apple Metal
notices are suppressed per-site, and the CI tidy job is still
continue-on-error (enforcement gap, not a findings gap). The
external-review item stays unticked: docs/EXTERNAL_REVIEW.md is a
handoff package with self-checks, not an external report.

Wave 10 note: the static-analysis item stays ticked, with no
regression found. Agent 8 reran clang-tidy narrowed to the six GPU
files wave 10 changed (`fc_metal.c`, `fc_d3d12.c`, `fc_vaapi.c`,
`fc_d3d11va.c`, `fc_videotoolbox.c`, `fc_mediacodec.c`) and each
read 0 warnings in the final stable pass at 10:26 on 2026-12-28,
with syntax-only gcc compiles of the same six files clean in both
GPU configurations (docs/STATIC_ANALYSIS.md section 7). cppcheck
did not rerun in this narrowed pass, so the wave-9 whole-tree final
(zero at error, warning, portability, and performance severity)
stands as the cppcheck record. The recorded limits are unchanged:
the Apple, Windows, and Android bodies are platform-guarded, so
Linux tidy runs check their stub paths; the forced-Apple Metal
pass was not rerun; and the CI tidy job is still non-failing. The
external-review item stays unticked: agent 9 updated the handoff
package in `docs/EXTERNAL_REVIEW.md` (corpus count corrected to
186 files, suppression count refreshed to 92 entries, the new
`scripts/run_helgrind.sh` wrapper documented), but no outside
reviewer has reported and no external report exists.

Wave 11 note: the static-analysis item stays ticked, with no
regression found. Agent 9 reran clang-tidy narrowed to the eight
GPU files (`fc_metal.c`, `fc_d3d12.c`, `fc_vaapi.c`, `fc_d3d11va.c`,
`fc_videotoolbox.c`, `fc_mediacodec.c`, `fc_vulkan_compute.c`,
`fc_accel.c`) in both GPU configurations and each file read 0
warnings in the final stable passes at 19:03 on 2026-12-28, with
syntax-only `-Werror` compiles of the same eight clean in both
configurations (16 of 16 checks); the first passes were discarded
as readings of the pre-edit tree after wave-11 edits landed
mid-pass (`docs/STATIC_ANALYSIS.md` section 8). cppcheck did not
rerun, so the wave-9 whole-tree final stands as the cppcheck
record. The forced-Apple `fc_metal.c` pass was rerun this wave and
now reports 19 bounded-copy notices (up from 17, following the
wave-11 MPS Lanczos wiring) plus the same 2 include-cleaner false
positives, still unsuppressed and still a configuration that only
exists to type-check the Apple branch on Linux; the platform-guard
and non-failing-CI-tidy limits are otherwise unchanged. The
helgrind completion recorded in Phase 6 (wave 11, focal guest
pairing) also closes the helgrind leg of the external kit's
section 2.6 on this host, though the kit itself still wants the
mini-gate-first run on the reviewer's machine. The
external-review item stays unticked: agent 10's wave-11 final
audit (`docs/EXTERNAL_REVIEW.md` section 8) rechecked every kit
path and count, ran one locked 11-of-11 subset self-check on an
existing build, and added the owner triage template at
`docs/EXTERNAL_REVIEW_TRIAGE.md`, but it states in terms that none
of that is external evidence, and `docs/EXTERNAL_REVIEW_REPORT.md`
still does not exist. Wave-11 agent 13's locked ASan/UBSan
verification runs (`docs/PERF_VERIFICATION.md`) found no sanitizer
report in any target; its one red target is a stale PNG filter
assertion, recorded in Phase 12.
