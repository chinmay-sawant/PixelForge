# Phase 11: security and reliability (target v0.9.0, continuous from Phase 1)

- [x] Fuzz every parser with libFuzzer/AFL targets in CI
- [x] Run ASan, UBSan, MSan and TSan builds in CI where supported
- [x] Audit integer overflow paths in all size calculations
- [x] Enforce allocation-size ceilings on all externally supplied dimensions
- [ ] Run static analysis (clang-tidy, cppcheck) with zero-warning policy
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
- Static analysis (still open): `docs/SECURITY.md` as-is records the wave-4 scoped run (62 warnings over core/memory/thread, cppcheck absent, CI non-fatal). Wave-5 tidy fixes are in the tree; the integration spot-check (locked clang-tidy on `src/core/*.c` against the wave-5 build's compile_commands) showed zero user-code warnings, down from 2 in the appendix. Wave 6 landed more tidy and cppcheck fixes across `src/` (including a recorded clang-tidy run on `src/gpu/fc_vulkan_compute.c` going from 107 warnings to 0, in `docs/GPU_VULKAN_KERNELS.md`), but no agent recorded a full-tree tidy final, a cppcheck final, or updated the `docs/SECURITY.md` appendix, so the zero-warning item stays unticked for lack of recorded evidence.
- Dependency/CVE scans: `.github/workflows/deps.yml` runs OSV-Scanner weekly and on manifest-changing PRs; `docs/DEPENDENCIES.md` inventories the (empty) third-party dependency set and the scanning policy, including the unpinned-scanner caveat.
- Leak checks: `docs/LEAK_CHECKS.md` records per-test coverage (in-process `fc_mem` baseline checks in every test plus LeakSanitizer via ASan in CI); the modified test suite passed in the wave-5 final runs.
- Corpus: `fuzz/corpus/` holds seed and truncated inputs (images, audio, an MP4) with `fuzz/corpus/README.md`; the review's PoC inputs still sit outside the corpus.
- Disclosure: reporting instructions are in `docs/SECURITY.md` (private GitHub advisory; no email or bounty yet).
- Independent review: `docs/SECURITY_REVIEW.md` is a same-project review by an agent who did not write the parsers. Wave 6 added a second same-project review (`docs/SECURITY_REVIEW2.md`) covering the wave-5 fixes, the bindings, CABAC, and the Vulkan path; it found one Go binding double-close hole and recorded a mid-review H.264 deblocking crash that the owner fixed before the review finished. An external pre-1.0 review is still outstanding, so that item stays unticked.
- Wave 6 follow-ups: the overflow audit follow-up in `docs/OVERFLOW_AUDIT.md` fixed two latent sites (`fc_mkv_write.c` signed-element bound, `fc_flac_encode.c` frame-count cast) and confirmed the parent H1, H3, and H4 fixes hold, with H2 partially closed (wrong picture possible, out-of-bounds read closed). The fuzz campaign in `docs/FUZZ_CAMPAIGN.md` ran all three libFuzzer targets for 90 seconds each with the library fully instrumented and produced no crash, leak, OOM, or timeout artifact.
