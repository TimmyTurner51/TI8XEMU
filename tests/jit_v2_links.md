# General native links in jit-v2

The largest change was on the C Silver Edition. During input, 95,019 jumps from a translated block ran a second translation and continued through another native link. The game and graph replays mostly reached ordinary instruction handlers. Sustained interactive speed remains below 6 MHz.

## Effective guest MHz

| Replay | Fixed | Previous jit-v2 | New jit-v2 | vs fixed | vs previous | Share of 6 MHz |
|---|---:|---:|---:|---:|---:|---:|
| FNAF intro | 3.211 | 3.206 | 3.207 | -0.12% | +0.05% | 53.5% |
| FNAF menu | 3.190 | 3.156 | 3.157 | -1.03% | +0.01% | 52.6% |
| FNAF transition | 4.567 | 4.811 | 4.812 | +5.35% | +0.01% | 80.2% |
| FNAF gameplay | 2.927 | 3.019 | 3.020 | +3.15% | +0.01% | 50.3% |
| Math menu | 1.564 | 1.711 | 1.743 | +11.46% | +1.86% | 29.1% |
| Y= editor | 2.029 | 2.009 | 2.004 | -1.25% | -0.26% | 33.4% |
| Graph setup | 2.304 | 2.298 | 2.299 | -0.21% | +0.04% | 38.3% |
| Graph math | 2.497 | 2.533 | 2.536 | +1.58% | +0.11% | 42.3% |
| CSE boot | 6.402 | 6.994 | 7.041 | +9.98% | +0.68% | 117.3% |
| CSE input | 1.617 | 2.551 | 2.689 | +66.33% | +5.42% | 44.8% |
| CSE Enter | 1.755 | 2.664 | 2.792 | +59.04% | +4.78% | 46.5% |

The previous build is 7ef8d3f. Headless CEmu ran the fixed and JIT settings in each build using private fixtures, CE OS 5.3.0.0037 and LCD DMA. Each result is 48 times the guest T-state difference divided by the CE cycle difference. Guest start and end counts match across all four runs. Fixed timings were identical between builds. Another run with link counters reproduced all 11 new JIT timings. Boot includes idle time. Small differences can depend on code placement. The Y= editor, FNAF menu, intro and graph setup are still slower than fixed.

## Where the links went

| Window | Previous dispatches | New dispatches | Direct exits | Entered a slot with matching PC | Continued through that slot |
|---|---:|---:|---:|---:|---:|
| FNAF gameplay | 361,515 | 359,337 | 2,178 | 0 | 0 |
| Graph math | 778,564 | 766,937 | 11,627 | 0 | 0 |
| CSE input | 1,018,956 | 637,735 | 287,143 | 95,474 | 95,019 |

Dispatches count the ordinary and linear fetch sites. Direct exits count generated JP (HL) instructions through a live opcode cell. These counters exclude the existing hand-written shortcuts. The last column requires the matching successor to reach its own direct exit before leaving the translation pool. Some paths end at a scheduler boundary. Counts are events and cannot be used as cycle shares.

The first version sent 95,474 CSE input links into indexed handlers with no matching translated PC. The trace showed two adjacent indexed memory bit writes. The compiler now looks for that instruction pattern at BIT branch destinations. It can publish a separate translation using the third IY slot, with 13 remaining general slots. Both halves of an address miss try the next IY slot. The code checks mappings, index, aliasing and budget before issuing either write. Guest flags survive and WZ records the last effective address.

In gameplay, 2,088 direct links reached an indexed XOR followed by a relative jump. In graph math, 3,502 went to an indexed BIT with no matching translation. Compiling those successors is a better next experiment than adding more lookup machinery.

## How the links work

- A translated exit knows the guest PC and the mapping checked at entry. When four instruction bytes are available in that bank, it can jump through the current handler for any of the 256 opcodes. The handler can be a fixed routine or another published translation. Links retain the address of the live table cell, so replacing a translation never requires walking backward through incoming links.
- Writable and decompressed destinations check the current opcode. A mismatch takes the normal handler for the newly fetched byte. The destination translation still checks its own operands. Cross-bank exits go through the mapping stubs patched by the memory subsystem. A four-byte fetch that straddles a boundary takes the normal bus path.
- Indexed BIT branches can link either outcome after committing flags, refresh and elapsed time. The shift kernel returns its outer loop condition directly to two generated exits. Long mutable BIT chains share a compact exit to keep the code and guards inside a 320-byte slot.
- On CSE, a guarded CALL can enter any opcode in the directly mapped low ROM region. It still writes the real guest return address. The return and polling paths reuse validated fetches when their preferred successor is absent. Stack boundaries, tight budgets and device exits retain their existing checks.

These links cover exits from supported translations. Arbitrary guest bytes are never executed as host control transfers. This pass does not keep a complete guest register file live across arbitrary callees.

## Size and verification

| Artifact | Previous bytes | New bytes | Saved |
|---|---:|---:|---:|
| Archived launcher (.8xp) | 64,698 | 64,592 | 106 |
| Uncompressed executable (.bin) | 119,780 | 117,997 | 1,783 |
| Translation pool | 5,120 | 5,120 | 0 |

The build omits unused legacy JIT tables, initialization and helpers. Sharing the byte emitter's bounds check reduced duplication in the compiler. The default legacy generator produced byte-identical assembly. A smaller intermediate build (64,104 bytes) reached 2.642 MHz during CSE input but had no matching translated successors in the three measured windows.

The fixed and JIT runs matched on 11,327 FNAF state hashes and grayscale samples, 2,201 graph records, the final parabola, the CSE state log and all six CSE frames. The final CSE display showed 2+3=5. Physical hardware and USB were outside this test.

The test runner passed 693 on-device compiler tests, 1,526 kernel comparisons, 4,263 copy and stack cases, 1,360 indexed cases and 10,596 synthetic fixture checks. Four Python unit tests also passed. New cases exercise destination edits, bank changes, operands crossing bank boundaries, stack returns, linked writes and short deadlines.

Use eZ80 + JIT to test this backend and Fixed for the control. For a local build, set JIT_V2=1 and HOST_PROFILE=1 before a full rebuild. See tests/jit_v2_results.md for regression commands. The package includes a patch against 7ef8d3f, benchmark data and the launcher. Supply your own ROM AppVars.
