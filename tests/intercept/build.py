"""Build a private CEmu CPU unit with short-mode execution and a guest checker."""
from pathlib import Path
import subprocess
import argparse
import re

here = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
for name in ("core", "symbols", "tests", "runner", "work", "out"):
    parser.add_argument(name, type=Path)
a = parser.parse_args()
a.out.mkdir(parents=True, exist_ok=True)
src = here.parents[1] / "src"


def replace(text, old, new):
    if text.count(old) != 1:
        raise ValueError("ambiguous hook " + old)
    return text.replace(old, new)


# Build a second, portable Z80 reference from the same project revision.
# Its memory callbacks have their own write set. Never load the guest ROM
# as host code or run either implementation's I/O during a trial.
z = (src/"z80.c").read_text().split("/* ---- public API ---- */")[0]
z = re.sub(r'^#include "(cseboot|mem|lcd84)\.h"$', '', z, flags=re.M)
z = replace(z, '#include "z80.h"', '''#include "z80.h"
#include <stdlib.h>
#include <stdbool.h>
extern uint8_t check_read(uint16_t);
extern void check_write(uint16_t,uint8_t);
#define mem_read check_read
#define mem_write check_write
#define mem_in(a) (abort(),0)
#define mem_out(a,b) abort()
#define mem_boot_call(c) abort()
#define cse_watch 0''')
z += '''
unsigned checked_step(Z80 *c) {
    uint8_t op=fetch(c);
    c->r=(c->r&128)|((c->r+1)&127);
    return exec(c,op);
}
'''
(a.out/"reference.c").write_text(z)
sy = {k:int(v,16) for k,v in re.findall(r"^(\S+)\s+= ([0-9a-fA-F]+)\s*$",
                                           a.symbols.read_text(),re.M)}
names = "next_op linear_next finished _g_rdbase _g_wrbase _fast_limit _fast_first _fast_second _g_flash_unlocked _model _fast_dispatch".split()
defs = "\n".join(f"#define AT{k} 0x{sy[k]:06x}u" for k in names)
s = (a.core/"cpu.c").read_text()
s = replace(s, "eZ80cpu_t cpu;", 'eZ80cpu_t cpu;\n'+defs+'\n#include "intercept.h"')
s = replace(s, "void cpu_execute(void) {", '#include "native.h"\nvoid cpu_execute(void) {')
s = replace(s, "    cpu_execute_continue:", "    cpu_execute_continue:\n        if (trial) goto short_start;")
s = replace(s, "extern uint32_t watch_pc;", "short_start: ;\n            extern uint32_t watch_pc;")
s = replace(s, "if (r->PC == watch_pc) sample_guest();", """if (!trial) {
                if (r->PC == watch_pc) sample_guest();
                if(active){charge_host();trace_frame();}
                if (enabled && (r->PC == ATnext_op || r->PC == ATlinear_next)
                        && !cpu.PREFIX && !cpu.SUFFIX && cpu.ADL) {
                    region();
                    if(active)previous_stamp=cpu.baseCycles+cpu.cycles;
                    if(cpu.cycles>=cpu.next)goto cpu_execute_continue;
                }
                if(active)previous_pc=r->PC;
            }""")
s = replace(s, "            cpu_inst_start();\n        } while", """            cpu_inst_start();
            if (trial) return;
        } while""")
s = replace(s, "static void cpu_trap_rewind(uint_fast8_t rewind) {",
            "static void cpu_trap_rewind(uint_fast8_t rewind) {\n    if(trial){fault=TRAP;return;}")
# Intercept at CEmu's port helpers, before the normal device side effects.
for marker, body in (("static uint8_t cpu_read_in(uint16_t pio) {", "port_dir=0;return 0;"),
                     ("static void cpu_write_out(uint16_t pio, uint8_t value) {", "port_dir=1;return;")):
    s = replace(s, marker, marker+'\n    if(trial){port_id=pio&255;'+body+'}')
for marker in ("static void cpu_halt(void) {", "static void cpu_execute_bli() {"):
    s = replace(s,marker,marker+'\n    if(trial)abort();')
(a.out/"cpu.c").write_text(s)
(a.out/"runner.c").write_text(a.runner.read_text())
w = a.work.read_text()
if "begin_scope();" not in w or "end_scope(region->name)" not in w:
    raise ValueError("Expected replay timing callbacks")
(a.out/"work.h").write_text(w)
# Compile the runner separately to avoid its local control.h shadowing CEmu's.
cc = ["gcc", "-O3", "-std=gnu11", "-I", a.core, "-I", here]
for unit in ("cpu","reference","runner"):
    options = ["-iquote",a.tests] if unit=="runner" else []
    if unit!="runner":
        options += ["-idirafter",src]
    subprocess.run(cc+options+["-c",a.out/(unit+".c"),"-o",a.out/(unit+".o")],check=True)
subprocess.run(["gcc",a.out/"cpu.o",a.out/"reference.o",a.out/"runner.o",
                a.core/"libcemucore.a","-lm","-o",a.out/"run"],check=True)
