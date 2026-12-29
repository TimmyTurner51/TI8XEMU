# Linked native control flow in jit-v2

The FNAF camera pan reached 3.019 MHz. CSE input improved 12.44% over the previous JIT. The Y= editor and the game menu are still about 1% slower than fixed. Boot includes idle time. None of the interactive windows reached 6 MHz.

## Effective guest MHz

| Replay | Fixed | Prior jit-v2 | New jit-v2 | vs fixed | vs prior | Share of 6 MHz |
|---|---:|---:|---:|---:|---:|---:|
| FNAF intro | 3.211 | 3.206 | 3.206 | -0.17% | -0.01% | 53.4% |
| FNAF menu | 3.190 | 3.157 | 3.156 | -1.04% | -0.03% | 52.6% |
| FNAF transition | 4.567 | 4.814 | 4.811 | +5.34% | -0.06% | 80.2% |
| FNAF gameplay | 2.927 | 2.968 | 3.019 | +3.14% | +1.73% | 50.3% |
| Math menu | 1.564 | 1.659 | 1.711 | +9.42% | +3.15% | 28.5% |
| Y= editor | 2.029 | 2.008 | 2.009 | -0.99% | +0.07% | 33.5% |
| Graph setup | 2.304 | 2.294 | 2.298 | -0.25% | +0.16% | 38.3% |
| Graph math | 2.497 | 2.516 | 2.533 | +1.47% | +0.69% | 42.2% |
| CSE boot | 6.402 | 6.828 | 6.994 | +9.24% | +2.43% | 116.6% |
| CSE input | 1.617 | 2.268 | 2.551 | +57.78% | +12.44% | 42.5% |
| CSE Enter | 1.755 | 2.397 | 2.664 | +51.78% | +11.15% | 44.4% |

The control and new JIT use the same 64,698-byte launcher with different CPU settings. Prior jit-v2 uses commit 18a2192 (63,419 bytes). The native code runs on the simulated CE using its existing 5 KiB translation pool. Each MHz value is 48 times elapsed guest T-states divided by elapsed CE cycles in headless CEmu under the CE OS 5.3.0.0037 profile with LCD DMA active. A second instrumented run reproduced all 11 timings. These are deterministic workload measurements. Small changes may depend on code placement.

## What stayed native

- In CSE input, a taken zero branch can enter a CALL handler and continue into the callee. The linked path ran 188,608 calls. The return path reads the actual guest stack and checks the current bank and opcode before entering an indexed continuation. It followed 192,694 returns, including returns from calls that entered through normal dispatch. A separate translation follows forward branches through a short indexed BIT subroutine, including its stack write, RET and following conditional branch.
- In graph math the compiler can jump directly back into its native comparison block after a short subroutine. It skips the entry guards only when the mappings are stable and a complete iteration fits before the next scheduler event. The comparison ran 7,544 times and the inlined loop body ran 4,248 times.
- In FNAF gameplay the untaken counter branch continued with the current count into the arithmetic handler 2,775 times. Another 2,088 blocks kept a variable shift loop in registers through a conditional skip, then performed both guest stack pops and the outer DJNZ. Mutable instruction bytes are checked at entry.
- Other control flow still uses the existing dispatcher. These paths do not enable unrestricted guest execution or reserve the eZ80 register file across arbitrary calls.

## Dispatch overhead

The replay driver counted the regular and linear fetch points. These counts measure dispatcher visits, not guest instructions or execution time.

| Replay | Fixed | Prior jit-v2 | New jit-v2 |
|---|---:|---:|---:|
| FNAF gameplay | 423,664 | 390,749 | 361,515 |
| Graph math | 826,974 | 782,736 | 778,564 |
| CSE input | 5,019,780 | 2,157,484 | 1,018,956 |

An intermediate version reduced CSE input dispatch visits to 1,493,300 but dropped to 2.248 MHz. The final version uses an aligned stack shortcut, links the short BIT routine and follows a relative jump into the restore path. Ordinary stack handling remains available at boundaries or when the shortcut is unavailable.

## Validation

The fixed and JIT runs matched the earlier fixed build on 11,327 FNAF state hashes and grayscale samples, 2,201 graph records, the final parabola, and six CSE snapshots including 2+3=5. These checks compare the same guest times. Real CE hardware was not tested.

The test runner passed 4,203 copy, stack and control-flow cases, 840 indexed BIT cases, 693 compiler cases, 1,526 kernel comparisons and 10,596 existing fixture checks. Four Python unit tests also passed. New cases cover modified return addresses, short deadlines, repeated loop entries, shift counts, stack residue and both branch outcomes. See tests/jit_v2_results.md for build and regression instructions. Use eZ80 + JIT to test this backend and Fixed for the control.
