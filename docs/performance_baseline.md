# Performance baseline and acceptance

> Version: 1.2.0 (same as the CMake project version)
> Scope: end-to-end pipeline from image input to result output; does not include a real camera capture thread.

## 1. Why this document exists

Functional gates prove correctness and fail-closed behavior, not speed. This project turns performance readings into a reproducible, same-host relative-regression gate instead of an absolute millisecond line that would only produce false alarms on different CPUs, memory and load.

## 2. Measurement contract

- Test seat: `testPipelineBench()` in `tests/soak_test.cpp`, carried by ctest's `SoakTest`.
- Chain: a local synthetic 640x480 8-bit image (read from disk -> HALCON image -> OpenCV morphology -> Blob -> formula -> conditional count -> delay), 6 nodes, neighbors connected by port compatibility.
- Scheduling: `FlowMode::Continuous`, `loopIntervalMs=0` (full speed), executor's own stats logging disabled.
- Warm-up: idle for 1 second after start to exclude first-frame read/lazy-init cost from the window.
- Window: 8 seconds by default (`VFP_BENCH_SECONDS`), executor stats snapshot polled every 100 ms; does not depend on the performance panel UI.
- Two arms: `VFP_BENCH_DB=0/1` measure without and with per-round batched DB writes. The singleton cannot switch paths inside one process, so the script starts the executable twice.
- Output: one ASCII `BENCH-RESULT ...` line, stably parsed by `tools/measure_pipeline_bench.py`; optionally appended to `VFP_BENCH_REPORT`.

## 3. Frozen baseline (2026-11-27, measured on this host)

| Arm | rounds/s | wall ms per round | process CPU ms per round |
|---|---:|---:|---:|
| no DB | 144.65 | 6.390 | 14.751 |
| with DB | 134.82 | 6.891 | 15.133 |

These numbers are **not** acceptance targets; they are reference readings frozen on this host. Re-freeze explicitly when moving to another machine; never impose them on a field machine.

## 4. Gate semantics

- Entry: `tools/ci.ps1` runs `tools/measure_pipeline_bench.py` after all ctest suites pass; failure exits with code **20**.
- Judgement (only significant regressions are red):
  - wall ms per round <= baseline x 1.30
  - throughput >= baseline x 0.75
  - CPU ms per round <= baseline x 1.50
  - structural hard conditions: complete reading, >=3 rounds in the window, zero failed rounds, CPU sampling advanced
- Self-proof: `python tools/measure_pipeline_bench.py --selfcheck` proves every judgement can fail on its own, so GREEN cannot mean "not wired".
- Re-freeze: after a performance-affecting change, run both arms with `--seconds 8`, write the new numbers plus date and reason into `BASELINE` in the script, and update the table above. Widening tolerances alone is not a re-freeze.

## 5. Low-risk optimizations already landed

- Round-end send drain uses a condition variable instead of a 2 ms busy poll (`CommunicationNodeBase`).
- Performance panel still accumulates per-node statistics, but table refresh is throttled to 100 ms to avoid flooding the GUI event queue at high frame rates.
- `flowExecutionTime` now has an emit point, so the panel's flow-duration label is no longer a dead wire.

## 6. Not covered / follow-up

- **Real MVS camera capture**: this benchmark uses local images and does not represent the MVS acquisition path. Making capture asynchronous must first solve shared global-handle frame stealing, handle-destroy UAF, single-buffer races, and the 1:1 gating semantics of software/hardware triggers. It is not wired into the product path without hardware-in-the-loop.
- **Pure data plane ready**: `LatestFrameQueue` (bounded, latest-frame-wins, frame-number gaps/duplicates, local replacement separated from SDK packet loss) has its own unit test and can be wired once a camera is available.
- **Format conversions**: OpenCV nodes still pay repeated full-frame HImage<->Mat conversions; cross-node buffer reuse is an architecture-level change and has not been attempted.
- **Absolute acceptance targets**: require product/line inputs for target FPS, P99 frame latency and a continuous-run memory ceiling before the relative gate can be upgraded to absolute acceptance.

## 7. Optional phase profiling (OP-070)

- The executor has an opt-in phase profiler (`setPhaseProfilingEnabled`, default off). It records microsecond samples for `propagate`, `param_resolve`, `node_execute`, `output_collect` and `round_end`; these are wall-clock execution stages, not a split of HImage/Mat conversion or allocation counts.
- Bench usage: `python tools/measure_pipeline_bench.py --seconds 8 --phases --log-dir build/op070-bench --json build/op070-bench.json`. Each arm writes `phase_profile_db0.json` / `phase_profile_db1.json` under the log directory and prints nearest-rank p50/p95/p99/max. The test enables sampling only after the 1 s warm-up so samples cover the same window as the round counters.
- `total_us`, `mean_us` and `max_us` cover all calls; percentiles use the retained samples. Each phase retains at most 200000 samples and then sets `samples_truncated=true` while continuing to accumulate totals. The JSON schema is `vfp-phase-profile-v1`.
- Profiling adds timers, mutex-protected accounting and sample allocation. A short `--phases` run can therefore move the relative gate; do not re-freeze the baseline from a profiled run. Use the normal unprofiled command for regression verdicts and phase JSON for diagnosis only.
- 2026-12-10 diagnosis: the with-DB arm's extra cost is concentrated in `round_end` (mean 1314 us vs 238 us without DB; p99 36.9 ms, max 42.9 ms), while `node_execute` is essentially equal across arms (903 us vs 881 us). The p99/max spikes are consistent with SQLite commit/fsync stalls, not algorithm time. A same-disk SQLite probe (WAL, 7-row transactions, 400 commits) measured median commit latency of **11.9 ms with `synchronous=FULL`** (p99 92 ms) versus **0.1 ms with `NORMAL`**; index maintenance for 7 rows is microseconds by comparison. Conclusion: the with-DB arm is dominated by fsync/disk latency on this host, not by `idx_results_record` or the round-identity writes. Follow-up is a product decision on durability (`synchronous=NORMAL` under WAL trades recent-transaction loss on OS crash for throughput), AV exclusions, or faster storage - not a code regression fix. Do not re-freeze the baseline until that decision is made.
- Decision (2026-12-10): keep `synchronous=FULL`. Inspection records are traceability data; losing the last transactions on an OS crash is not acceptable for a production inspection log. The db1 arm cost is therefore I/O-bound by design: the relative gate stays as is, a RED reading under load remains a W0 environment observation, and the baseline is not re-frozen. Revisit only with faster storage, an AV exclusion, or an explicit product decision to accept lossy durability.
- Still missing before OP-070 can be called complete: separate HImage/Mat conversion and allocation/copy accounting, queue and UI-event cost, cold-vs-hot comparisons, long-run resource trends, and real-camera/device measurements.
