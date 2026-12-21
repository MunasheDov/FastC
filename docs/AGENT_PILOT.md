# FastC agent pilots

## Cold-start verification trial at a360299

[Six results](agent_pilot/cold.csv). Fresh gpt-5.6-luna sessions in parallel local clones (managed worktrees unavailable). No parent conversation, solution hints or follow-up coaching; harness and project instructions still apply. Orders supplied task, clone, preserve coverage/no new Python dependencies, commit locally, report discovery/failed attempts/checks and aim for 24 requests. Harness request totals are not guaranteed to equal tool calls. Peak context is not token spend. Worker benchmarks ran under concurrent load; prior pilots used different tasks, so this cannot establish onboarding causality.

All six committed, four tested the intended workload, one reported the full suite. All three player agents missed fixture prerequisites initially. Four reported missing Git identity (clone setup, not product friction). No worker delivered native migration; the order asked for a small cost reduction, not a port. ManagerC optimized the wrong gate. Selection missed native player scenarios. Tags claimed 17.94→13.72 s but duplicated response parsing; playback halved maximum polls, not measured requests, and slowed down. Core retained PCM without a cap. No unchanged merges. Adapted Clang parallelism to avoid nested pools: isolated 14-check gate at jobs 1/4 alternated 1170/532 and 1149/510 ms. Full runner retains jobs 1 internally.

Next experiment: give matched tasks to old/new onboarding cohorts, preconfigure Git identity, provide one build-and-run target per shard, and require a named workload plus paired timings and a negative coverage check. Record discovery commands directly rather than inferring doc usage from self-reports.

## FastC pilot 1 — can a bounded worker iterate quickly?

[Run rows, in launch order](agent_pilot/runs.csv) · [frozen scenarios](../scripts/agent_pilot.py) · revision 826c53a with verification docs/gates pending. Serial fresh subagents, no parent repairs or trial merges. `qwen4` and `invalid/qwen4` were rejected before dispatch; substituted gpt-5.6-luna with approval. No model size or price assumptions. Earlier Gemini audit in TODO and subagent notes in MUSICPLAYER_AAR are qualitative; test_timings.tsv is not an agent log.

|Arm|Accepted|Worker seconds incl failures|Seconds per accepted|Median first post-edit check|
|---|---:|---:|---:|---:|
|A Luna fresh|3/4|131.3|43.77|161.89 ms|
|B Luna persistent|4/4|129.7|32.43|10.13 ms|
|C default, intended persistent|3/4|76.4|25.47|not run|

**Feasible, not demonstrated superior.** B met the ≥3 acceptance target but failed the lower worker-time criterion vs C. C workers reported a scratch-directory shell restriction: one stopped before editing and three submitted unchecked changes. This is an invalid controlled speed comparison; those three passed independent grading. First task required pre/post checks; after 1C, prompt added 'if permitted'. Use a preflight to require equal check access before repeating. No claim that Luna is the least capable or fastest model.

Tasks: 1 demo step cycling + undo, 2 seeded ControlPad mask regression, 3 ManagerC color blending and 4 Music Player redundant sort requests. Last two use extracted code in small drivers, not full apps. Each worker was instructed to read TASK only in its trial, check before/after, max three repairs, no other files or agents. Hidden cases were withheld by instruction, not a security boundary. Fresh grading separately ran public and edge sequences. A's first post-edit public checks passed 3/4. 3A repaired once, then passed visible checks but left dark punctuation unchanged. B passed all four on the first checked edit. Every B baseline failed on gen 2 and reused the Host for uncached gen 3. No B worker needed a second patch. **Rapid repeated repair remains untested.**

Across matched successes 1/2/4, warm checks saved 141/159/154 ms, while worker times differed by seconds. Including baseline checks, A spent 1.424 s (~1.1%) and B 0.475 s (~0.37%) inside check execution, excluding client launch and tool overhead. Don't extrapolate the ~16× check speedup to task speed. Prioritize harder multi-edit tasks, compact failure explanations and more scenarios per invocation before further compiler work. Four tasks are a feasibility sample only.

CSV: sum worker_s by arm and divide by pass count; timings are Prospero task durations and runner milliseconds, not inference costs. Add both grade times/1000 to each worker duration for serial service time excluding queueing (grading was batched). Blank = unavailable. Prefix is SHA256 of final editable source, including unchanged 1C. No reliable per-trial inference counts, clone deltas, patch sizes or parent timing recorded.

## Repeat on Linux

Build `make fastc`. Use a new absolute empty scratch directory accessible to every worker. `python3 scripts/agent_pilot.py prepare "$ROOT"`; start `python3 scripts/agent_pilot.py serve "$ROOT"` separately. Assign one fresh worker per ID to its TASK, then independently `python3 scripts/agent_pilot.py grade "$ROOT" 1A` etc.; `python3 scripts/agent_pilot.py stop "$ROOT"`. Local checks.jsonl records source hashes, failures, generations and timings; join by trial to worker reports, retain aborts, never publish private prompts. Verify with `python3 tests/agent_pilot_test.py` and `python3 tests/repetition_test.py` separately from `make test-all`.

Implementation assignments outside experiment (seconds/requests): Luna docs and gates 115/22 (parent corrected skip counting and rendered boundary); default detector 690/55; UI 211/31; Host integration 181/20; pilot harness 290/23. First three concurrent. Parent integrated and independently tested. Do not pool these with trials.

## Repetition review

`python3 scripts/repetition.py scan .` produces the ignored snapshot. Refresh manually after changes. In ManagerC choose Color → Repetition; inspect counts/peer lines or sort the table by repeated tokens. `project repetition apps/musicplayer/app.c` queries the snapshot. Unknown is not clean. `make repetition BASE=<commit>` advises on changed C/H versus the chosen baseline. No SQL or new agent tool required. A full scan took roughly six seconds here; keep it outside the edit loop.

The initial scan covered 168 files. Music Player app.c:1745 and :2644 point to similar folder/SoundFont picker keyboard navigation; consider extracting the shared selection transition while keeping modal policies separate. Similar X11 and D3D operations and repeated test setup may be intentional. Matched tokens are **not removable tokens**. Review semantic ownership and variation before extracting anything. The scanner will miss equivalent algorithms written differently.
