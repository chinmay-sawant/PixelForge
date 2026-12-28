# External review triage template

This file is a template. It holds no findings by itself.

When an external report arrives at `docs/EXTERNAL_REVIEW_REPORT.md`,
copy this file, or add a new intake table under a dated heading in this
file, and map one report finding to one row. The owner triage record
that `docs/EXTERNAL_REVIEW.md` section 5, item 5 requires comes from
this completed table, not from the template on its own. Filling the
template in does not tick the Phase 11 external review item. The
report in `docs/EXTERNAL_REVIEW_REPORT.md` and items 1 to 6 in
section 5 of the package still govern that.

Report mapping fields, filled once per report:

| Field | Value |
| --- | --- |
| Report path | `docs/EXTERNAL_REVIEW_REPORT.md` |
| Reviewer and organisation |  |
| Reviewer is outside the project, stated in report | Yes or no |
| Date report received |  |
| Commit reviewed, from report |  |
| Advisory reference, if any |  |

## Finding intake table

One row per external finding. Add rows as needed and delete unused
template rows before relying on the table.

| ID | Finding, short title | Severity | Location, file and function | Status | Fix commit | Verification |
| --- | --- | --- | --- | --- | --- | --- |
| EXT-0001 |  |  |  | Open |  |  |
| EXT-0002 |  |  |  | Open |  |  |
| EXT-0003 |  |  |  | Open |  |  |

Status values:

- Open. Recorded, not yet worked.
- Acknowledged. A maintainer has accepted the report as received and
  is checking it.
- Fix in progress. Work has started, no fix commit yet.
- Fixed. Fix code is in the tree, with the commit recorded.
- Verified. Someone other than the fix author reran the reproducing
  input, the PoC, or the affected test, and recorded the result in
  the verification column.
- Accepted risk. No code change. The row records the reason and the
  input conditions that keep the site safe.
- Duplicate. The finding matches a row in section 4 of
  `docs/EXTERNAL_REVIEW.md`, or an earlier EXT row. Name that ID in
  the verification column instead of opening a second fix.

The verification column holds the evidence, in short form. Name the
reproducing input or test, the build flags, and the outcome. A row
that says only "tested" does not meet section 5, item 5.

## Proposed response targets

The targets below are PROPOSED policy for maintainers to adopt. They
are not in effect. Nothing in `docs/SECURITY.md` or elsewhere in this
repo states them as current policy today. A maintainer who adopts
this template should state in the filled copy whether these targets
were adopted, changed, or set aside.

| Severity | Proposed target | Reading of the target |
| --- | --- | --- |
| Critical | 7 days to a fix, or to a written mitigation note | The note states what stops exploitation until a fix lands, and who owns the remaining work. |
| High | 30 days | Fix landed and verified, or a written reason it cannot land in that window. |
| Medium | 90 days | Fix landed and verified, or an accepted risk row with reasons. |
| Low | Best effort | No date promised. The row stays open with an owner until it is fixed or accepted as risk. |

Days count from the date the report was received, recorded in the
report mapping fields above. The acknowledgement step in the
disclosure timeline is separate and applies at every severity.

## Disclosure timeline template

One timeline per report. Fill the date and owner columns as events
happen. Keep vulnerability detail in the private advisory channel
named in `docs/SECURITY.md`. Do not put a working exploit or a
crashing input in a public issue, pull request, or discussion before
a fix exists.

| Step | Date | Owner | Notes |
| --- | --- | --- | --- |
| Report received through the private advisory channel |  |  | Record the channel reference here, not the exploit detail. |
| Acknowledged to the reporter, proposed target 72 hours |  |  | State receipt, and whether the report is being checked. |
| Reproduced or ruled out |  |  | Name the input, build, and outcome, or the reason for ruling it out. |
| Fix landed |  |  | Record the commit. Link the intake row ID. |
| Fix verified |  |  | Rerun result, PoC verdict, or test name. Verifier is not the fix author where staffing allows. |
| Coordinated disclosure |  |  | Date the reporter and maintainers agreed to publish, and what shipped with it. No public exploit material with the report, per section 5, item 6 of the package. |

## Worked example

One filled row, from wave 8 finding 1. It is an example of the shape
a completed row should take. It is not an external report. The
finding came from a teammate static review inside the project, and
`docs/SECURITY_FIX_TODO.md` records it as row 1.

| ID | Finding, short title | Severity | Location, file and function | Status | Fix commit | Verification |
| --- | --- | --- | --- | --- | --- | --- |
| W8-1, example EXT mapping EXT-0001 | P-frame slice boundary. A later slice header sets `first_mb` past the coded macroblock count, and decode runs past the grid. | Critical | `src/video/fc_h264_p.c`, `p_peek_slices` and `p_state_decode_p` | VERIFIED | `4ceb626` | PoC verdict CONFIRMED-FIXED in `docs/SECURITY_POC_RESULTS.md`, finding 1. Old tree under ASan and UBSan shows a heap-buffer-overflow write in `p_decode_mb_full`. New tree returns clean `FC_ERR_INVALID_FORMAT`, exit 0, no sanitizer report, and a valid control stream still decodes. Integration reran the affected tests before flipping the row to VERIFIED. |

How that row moved, report to disclosure:

1. Report. A teammate static review in wave 8 listed 22 findings,
   this one Critical. The pre-fix tree was commit `5058e92` plus the
   working tree version of `src/video/fc_h264_p.c` at the start of
   wave 8. The PoC document records that the `5058e92` version of
   that file was an earlier prototype without the vulnerable
   function, so the old tree for verification was rebuilt from the
   wave 8 start working tree files.
2. Fix. Wave 8 agents added bounds checks so later slice peeks must
   strictly increase and stay below the total macroblock count, and
   the first peek is checked before allocation. The fix record in
   `docs/SECURITY_FIX_TODO.md` row 1 cites the checks at
   `src/video/fc_h264_p.c:4292`, `:4301`, and `:4396` in that wave
   numbering.
3. PoC verification. Agent 16 rebuilt old and new trees, ran its own
   harness against both, and recorded CONFIRMED-FIXED for finding 1
   in `docs/SECURITY_POC_RESULTS.md`. A valid control stream decoded
   on both trees, which separates the crafted slice from a broken
   fixture.
4. Integration verification. Agent 20 reran the affected tests and
   flipped row 1 from FIXED to VERIFIED. Final wave 8 counts in
   `docs/SECURITY_FIX_TODO.md` are 17 VERIFIED, 5 FIXED, and 0 OPEN.
5. Commit. The wave 8 fixes landed in commit `4ceb626`, "Wave 8:
   security fixes for 22 external-review findings". That commit
   spans the pre-fix base `5058e92` to the fixed tree. No separate
   public disclosure step is recorded for this internal finding, so
   the disclosure row in a real external timeline stays blank here
   rather than invented.
