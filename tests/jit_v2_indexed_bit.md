# Indexed BIT and conditional branches

CSE input improved from 1.743 to 2.140 MHz in jit-v2. The two most frequent compiled paths handled 96,208 and 95,040 calls during input. Visits to the original IY BIT handler fell from 780,795 to 113,179. Neither gameplay nor the inner graph math window executed a compiled BIT chain.

## Effective guest MHz in headless CEmu

| Window | Fixed | Prior jit-v2 | jit-v2 | vs fixed | vs prior | BIT block exits |
|---|---:|---:|---:|---:|---:|---:|
| FNAF intro | 3.211 | 3.209 | 3.208 | -0.10% | -0.04% | 0 |
| FNAF menu | 3.190 | 3.163 | 3.161 | -0.89% | -0.06% | 0 |
| FNAF transition | 4.567 | 4.823 | 4.818 | +5.49% | -0.10% | 0 |
| FNAF gameplay | 2.927 | 2.962 | 2.960 | +1.12% | -0.06% | 0 |
| Math menu | 1.564 | 1.582 | 1.663 | +6.32% | +5.09% | 2,362 |
| Y= editor | 2.029 | 2.021 | 2.010 | -0.93% | -0.54% | 247 |
| Graph setup | 2.304 | 2.301 | 2.300 | -0.16% | -0.02% | 295 |
| Graph math | 2.497 | 2.506 | 2.498 | +0.07% | -0.31% | 0 |
| CSE boot | 6.402 | 6.477 | 6.727 | +5.07% | +3.86% | 5,811 |
| CSE input | 1.617 | 1.743 | 2.140 | +32.37% | +22.76% | 191,248 |
| CSE Enter | 1.755 | 1.882 | 2.274 | +29.52% | +20.81% | 41,148 |

Fixed and jit-v2 use the same 61,547-byte launcher with the CPU setting changed. Prior jit-v2 uses cc0c1b0 (60,188 bytes). CEmu ran the CE OS 5.3.0.0037 profile at 48 MHz with LCD DMA. Effective MHz equals 48 times elapsed guest T-states divided by elapsed CE cycles. The guest windows are identical between builds. A second jit-v2 run with host-side exit counters reproduced all 11 cycle counts. Execution and translation both run inside the simulated CE. Boot includes idle time. Small changes can depend on code placement.

At 6 MHz as the target, gameplay reached 49.3%, graph math 41.6% and CSE input 35.7%. The editor lost 0.93% versus fixed despite a few successful entries. The entry checks also run on unmatched instructions. Look at the copy and stack paths in gameplay and the repeated LDI and arithmetic sequences in graphing before adding further indexed gates.

## Translation

The sampler recognizes two to four adjacent IX or IY BIT instructions with Z/NZ branches. It can extend through LD A,(nn), OR A and JR Z/NZ to another indexed test, giving up to 13 guest instructions. A second IY path follows a short forward JR to another pair. There are no hardcoded guest addresses. Cache capacity remains 16 × 320 bytes.

The native block guards the entry PC, instruction mapping, index register, direct RAM mapping and remaining time before doing guest work. Mutable code is compared on entry. The tests reload their operands and defer the flag write until an exit. A taken conditional CALL exits at the CALL instruction so the normal handler owns stack checks and timing. The bridge preserves OR flags on a taken JR and clears carry before the following BIT. See [execution model](jit_v2.md#execution-model) and [build and regression instructions](jit_v2_results.md#repeat-the-tests).

## Checks

- 840 indexed cases compared the two cores in CEmu, including 204 confirmed translated exits. They cover signed displacements, both indexes, early branches, conditional calls, the OR bridge, tight deadlines, two cached entries, changed code, data, index and mapping.
- 693 compiler cases, 1,526 kernel comparisons, 10,596 fixture checks and four Python tests passed.
- Both settings matched the earlier fixed run on 11,327 guest-time state and grayscale samples from the SE camera pan, 2,201 graph records, the parabola and six CSE snapshots including 2+3=5. Snapshots taken at the same elapsed CE time can show different animation frames. These checks cover the replay windows only.
