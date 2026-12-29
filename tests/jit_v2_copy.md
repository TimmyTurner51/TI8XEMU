# Native copies, stack operations and arithmetic in jit-v2

CSE input gained 6.00% over the previous jit-v2 build. The graph math and gameplay gains were below 1%. The Y= editor and FNAF menu each remained about 1% slower than fixed. The boot interval includes idle time and cannot establish sustained 6 MHz execution.

## Effective guest MHz

| Replay | Fixed | Prior jit-v2 | New jit-v2 | vs fixed | vs prior | Share of 6 MHz |
|---|---:|---:|---:|---:|---:|---:|
| FNAF intro | 3.211 | 3.208 | 3.206 | -0.16% | -0.07% | 53.4% |
| FNAF menu | 3.190 | 3.161 | 3.157 | -1.01% | -0.12% | 52.6% |
| FNAF transition | 4.567 | 4.818 | 4.814 | +5.40% | -0.09% | 80.2% |
| FNAF gameplay | 2.927 | 2.960 | 2.968 | +1.38% | +0.26% | 49.5% |
| Math menu | 1.564 | 1.663 | 1.659 | +6.08% | -0.23% | 27.6% |
| Y= editor | 2.029 | 2.010 | 2.008 | -1.06% | -0.14% | 33.5% |
| Graph setup | 2.304 | 2.300 | 2.294 | -0.41% | -0.25% | 38.2% |
| Graph math | 2.497 | 2.498 | 2.516 | +0.78% | +0.71% | 41.9% |
| CSE boot | 6.402 | 6.727 | 6.828 | +6.65% | +1.50% | 113.8% |
| CSE input | 1.617 | 2.140 | 2.268 | +40.32% | +6.00% | 37.8% |
| CSE Enter | 1.755 | 2.274 | 2.397 | +36.55% | +5.43% | 40.0% |

The fixed and new jit-v2 columns use the same experimental 63,419-byte launcher. The prior jit-v2 column uses fe6ffa1 (61,547 bytes). The CPU translated the code inside the simulated CE. Host-side counters only observed execution. Headless CEmu used the CE OS 5.3.0.0037 profile with LCD DMA active at 48 MHz. Effective MHz equals 48 times elapsed guest T-states divided by elapsed CE cycles. All 11 guest windows had the same endpoints, and a second instrumented run reproduced every cycle count. These deterministic replays measure specific workloads. Small differences can depend on instruction placement.

## Which paths ran

- Graph math ran 6,670 native copy blocks. Each handles two to nine consecutive LDIs and optionally RET. The compiler favors a shared suffix ending at RET. It uses the run length for the host LDIR, even when guest BC wraps through zero. It preserves forward overlap and reconstructs guest flags from the last byte. The sampled gate runs after decoding ED A0 on the SE.
- The graph comparison ran 7,544 times. Of those, 4,248 continued through a back edge with an inlined DEC HL subroutine. The native block writes the return word after reading the operand and keeps SP unchanged across CALL and RET. The intermediate version that stopped before this subroutine slowed graph math to 2.456 MHz.
- FNAF ran 2,826 combined counter updates and comparisons during the SE camera pan. It used no repeated LDI blocks in that interval. The compiler can also follow a word update directly into RET. The older fixed core already combines several stack-based LDIR setup sequences.
- CSE input used 94,313 AF saves, 96,546 restores and 96,168 combined latch reads and returns. Pending interrupts pass through the existing EI handling. The test enters 2+3 and confirms 5.

## Validation

The CE-side runner matched 1,853 new fixtures, including 1,046 that entered native helpers. Cases include stack residue, pending interrupts, self-modification, bank crossings, overlapping copies, tight budgets and 16-bit wraparound. The existing 693 compiler, 1,526 kernel, 840 indexed BIT and 10,596 fixture checks passed, as did four Python tests.

Both settings matched the earlier fixed core at 11,327 FNAF state and grayscale samples, 2,201 graph checkpoints, the final parabola and six CSE snapshots. These checks compare aligned guest time. Physical CE operation remains untested for this build.

Use the build and regression instructions in tests/jit_v2_results.md with a matching private SE launch image and map. Select eZ80 + JIT for the experimental backend and Fixed for the control.
