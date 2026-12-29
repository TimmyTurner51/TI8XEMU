.DEFAULT_GOAL := all
NAME ?= TI8XEMU
PREFER_CSE ?= 1
COMPACT_HUD ?= 1
GUESTUSB ?= 1
USB_TRACE ?= 0
USB ?= 0
CEWIRE ?= 1
JIT ?= 1
JIT_V2 ?= 0
CHAIN ?= 1
RAMJIT ?= 1
LIVEUSB ?= 1
T6A04_FAST_PORTS ?= 1
DESCRIPTION ?= "TI-8x Emulator"
ARCHIVED ?= YES
LTO := NO
COMPRESSED ?= YES
COMPRESSED_MODE ?= zx0
AUTORUN ?= 0
CFLAGS ?= -Wall -Wextra -O2
CSE_RAMCOPY ?= 1
CSE_WORKSPACE ?= 1
CFLAGS += -DUSB_TRACE=$(USB_TRACE) -DCOMPACT_HUD=$(COMPACT_HUD) -DCSE_WORKSPACE=$(CSE_WORKSPACE)
CFLAGS += -DCSE_RAMCOPY=$(CSE_RAMCOPY) -DPREFER_CSE=$(PREFER_CSE) -DCEWIRE=$(CEWIRE) -DGUESTUSB=$(GUESTUSB) -DJIT=$(JIT) -DJIT_V2=$(JIT_V2) -DCHAIN=$(CHAIN) -DRAMJIT=$(RAMJIT) -DLIVEUSB=$(LIVEUSB) -DT6A04_FAST_PORTS=$(T6A04_FAST_PORTS) -DTI84EMU_CE -DTI84_ROM_COMPRESSED=0 -DAUTORUN=$(AUTORUN)
ifeq ($(USB)$(GUESTUSB),11)
$(error Select only one USB backend)
endif
ifeq ($(USB),1)
CFLAGS += -DUSB_BRIDGE
endif
ifndef CEDEV
$(error Set CEDEV to the CE toolchain directory)
endif
include $(CEDEV)/meta/makefile.mk

# Leave decompression space for the optional 8 KiB USB inbox.
ifeq ($(USB),1)
$(OBJDIR)/$(SRCDIR)/z80.c.src: CFLAGS += -Oz
$(OBJDIR)/$(SRCDIR)/bridge.c.src: CFLAGS += -Oz
endif

$(OBJDIR)/$(SRCDIR)/mem.c.src: CFLAGS += -Oz
$(OBJDIR)/$(SRCDIR)/cseboot.c.src: CFLAGS += -Oz
$(OBJDIR)/$(SRCDIR)/cseverify.c.src: CFLAGS += -Oz
$(OBJDIR)/$(SRCDIR)/emu.c.src: CFLAGS += -Oz
# Optimize the C color controller for size. Bulk LCD transfers stay in assembly.
$(OBJDIR)/$(SRCDIR)/color.c.src: CFLAGS += -Oz
# Keep the hand-assembled history and mix routines for full rows.
$(OBJDIR)/$(SRCDIR)/lcd84.c.src: CFLAGS += -Oz
$(OBJDIR)/$(SRCDIR)/z80.c.src: CFLAGS += -Oz
$(OBJDIR)/$(SRCDIR)/cewire.c.src: CFLAGS += -Oz
$(OBJDIR)/$(SRCDIR)/seusb.c.src: CFLAGS += -Oz
$(OBJDIR)/$(SRCDIR)/jit.c.src: CFLAGS += -Oz
$(OBJDIR)/$(SRCDIR)/jit_v2.c.src: CFLAGS += -Oz

# Keep menus compact to leave space for native handlers.
$(OBJDIR)/$(SRCDIR)/main.c.src: CFLAGS += -Oz

src/resident.h: tools/resident.py
	python tools/resident.py

$(OBJDIR)/$(SRCDIR)/jit.c.src: src/resident.h

export JIT_V2
src/fast.asm: tools/hotpaths.py tools/hotpaths.json tools/gen_fast.py tools/extended.py tools/decimal_ops.py tools/portable.py tools/jit_templates.py tools/t6a04.py tools/blocks.py tools/bank.py tools/native.py tools/fused.py tools/v2kernels.py
	python tools/gen_fast.py


.PHONY: regen
regen:
	python tools/resident.py
	python tools/gen_fast.py
