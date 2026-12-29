# CE-side jit-v2 measurements

The biggest gain is in the CSE input replay. A count of 282,919 masked port reads and 188,680 memory tests reached the new paths. FNAF gameplay reached 49.4% of 6 MHz and graph math reached 41.8%. The 6.48 MHz boot interval includes idle time and does not establish sustained interactive speed.

## Effective guest MHz

| Replay | Original fixed | Previous jit-v2 | New fixed | New jit-v2 | vs new fixed |
|---|---:|---:|---:|---:|---:|
| FNAF intro | 3.217 | 3.217 | 3.211 | 3.209 | -0.05% |
| FNAF menu | 3.178 | 3.154 | 3.190 | 3.163 | -0.83% |
| FNAF transition | 4.573 | 4.834 | 4.567 | 4.823 | +5.60% |
| FNAF gameplay | 2.917 | 2.953 | 2.927 | 2.962 | +1.18% |
| Math menu | 1.564 | 1.583 | 1.564 | 1.582 | +1.18% |
| Y= editor | 2.029 | 2.022 | 2.029 | 2.021 | -0.40% |
| Graph setup | 2.304 | 2.300 | 2.304 | 2.301 | -0.14% |
| Graph math | 2.497 | 2.501 | 2.497 | 2.506 | +0.38% |
| CSE boot | 6.402 | 6.392 | 6.402 | 6.477 | +1.16% |
| CSE input | 1.617 | 1.655 | 1.617 | 1.743 | +7.83% |
| CSE Enter | 1.755 | 1.793 | 1.755 | 1.882 | +7.21% |

The original and previous columns use commit e36bbd2. The two new columns use different CPU settings in the same launcher and share the new grayscale renderer. The CEmu replay driver recorded simulated CE cycles with LCD DMA active at 48 MHz under the CE OS 5.3.0.0037 profile. Each measurement is 48 times guest T-states divided by CE cycles. The final JIT run repeated with the same cycle counts. No simulator-assisted execution was enabled.

The FNAF test replays a camera pan on the SE. The graph replay includes the Y= editor and a parabola. The CSE workload enters 2+3 and checks the result. This is a deterministic comparison of particular guest windows. The small differences may be sensitive to code placement and workload.

## Which changes ran

- The compiler recognizes 3 to 12 register ALU operations. It keeps carry live through ADC and SBC, then reconstructs X/Y from the final accumulator before leaving the block. It declines memory operands and a leading carry consumer. Graph math retired 1,872 blocks starting with ADD A,A. An earlier ADD/compare translation displaced a longer native path and reduced throughput to 2.43 MHz. It was removed.
- The assembly blend records dirty halves while rolling the three grayscale history planes. It expands and copies only the affected region across three CE lines. In the gameplay window, 384 of 2,153 row redraws used half width. The LDI / LD A,B / OR C path drops the intermediate LDI flags when the counter test overwrites them. It ran 45 times during gameplay.
- CSE kernels handle masked reads of the existing link and input latches, conditional branches and selected follow-up tests. A taken JR back to a matching IN can continue directly while budget remains. The general OS loop still returns to dispatch. The port counters count individual reads. One CSE input replay visited the existing indexed BIT handler 780,795 times, making it a candidate for further work.

## Validation

Both candidate CPU modes matched the original fixed core on 11,327 FNAF state hashes and grayscale history and screen samples, 2,201 graph records, the final plot and six CSE snapshots. The checks cover the sampled state, not every instruction. The jit-v2 test runner passed 693 on-calculator compiler checks, 1,526 additional kernel comparisons and 10,596 existing fixture checks. The new tests use the same synthetic guest programs on both cores, including all allowed final ALU operations, JR Z and JR NZ back edges, 32-bit read-counter rollover and low remaining budgets.

## Repeat the tests

From the project root, set JIT_V2=1 and HOST_PROFILE=1 in the environment before invoking build.ps1. Use a full rebuild whenever changing backends. On Linux, run the following against a matching, private SE launch image with the emulator ready to start.

```sh
python3 tests/run_v2.py "$CORE" "$SE_IMAGE" bin/TI8XEMU.map --out loops.csv
```
