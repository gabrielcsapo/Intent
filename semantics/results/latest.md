# Intent determinism run

builds: gcc-O2, native, gcc-O0, clang-O2, gcc-asan; environments: plain, no-aslr, one-core; repeats: 2

## 1. Rule tests

92 of 92 rule tests pass in every build.

## 2. Differential run

447 program and command pairs, 11622 runs.
- unexpected differences: 0
- known open (counted apart): 0
- sanitizer reports: 0
- timeouts: 0

## 3. Hash soundness

13 groups of same-hash functions in different files called with the same inputs; 39 skipped (effects, or inputs this runner can't make); 0 inputs dropped because a call ran over 20 s.
- groups where one hash gave two results: 0

## 4. Replay

189 programs recorded once (688 events), then replayed 2457 times across the builds and environments in an empty folder.
- replays that differ from their recording: 0
- replays that left files behind: 0

## 5. Contracts only add failures

251 programs run and tested with every contract checked and with none.
- stopped at a broken contract, with the same output up to there: 6
  - semantics/rules/s12_contract_checked_in_every_command.intent run
  - semantics/rules/s12_failing_contract_is_a_failure.intent run
  - semantics/rules/s12_waiting_ensures_still_checked.intent run
  - semantics/rules/s16_chain_checks_its_first_entry.intent run
  - semantics/rules/s18_last_step_checks_contracts.intent run
  - semantics/rules/s4_par_map_fails_like_map.intent run
- changed by checking contracts: 0

## 6. Types and matches hold at run time

5124 runs and tests of the 111 programs that pass check, from parts 2 and 5.
- stopped at a type error or an unmatched value that check should have caught: 0

## 7. One written form

99 files (real programs, lib, rule tests) put through fmt in every build, and 396 copies of them printed at other widths or respaced put back through fmt.
- not in their one written form, a copy that comes back to another form, or fmt itself differs: 0

## Score: 0 unexpected (rule failures + differences + sanitizer reports + timeouts + unsound hashes + replay differences + replay writes + changes from contracts + type and match errors at run time + files not in their written form); 0 known open. 982 s.
