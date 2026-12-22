# NaN toolchain - a bunch of C files that make three + one binaries,
# now spread across a shitload of subdirectories like a real project
#
#   bin/nanac   compiler:  NaN source -> NaNAsm (our own assembly)
#   bin/nanasm  assembler: NaNAsm     -> .nanb bytecode (encrypted btw)
#   bin/nanvm   machine:   runs .nanb (or .nasm/.nan straight up)
#   bin/nma     dev tool:  labels + constants -> pure number NaN
#
# layout:
#   src/common     shared types + alloc + file io
#   src/frontend   the number tokenizer + parser (shared by both)
#   src/compiler   nanac: NaN -> NaNAsm, with the optimizer
#   src/assembler  nanasm: NaNAsm -> encrypted .nanb machine images
#   src/vm         the VM + the native hot-loop JIT
#   src/tools      nma, the macro assembler

CC      ?= cc
CFLAGS  ?= -O2 -std=c99 -Wall -Wextra

BUILDDIR = build
BINDIR   = bin
SRCD     = src

INC = -I$(SRCD)/common -I$(SRCD)/frontend -I$(SRCD)/compiler \
      -I$(SRCD)/assembler -I$(SRCD)/vm

CORE = $(SRCD)/common/util.c
FRONT = $(SRCD)/frontend/lexer.c $(SRCD)/frontend/parser.c
BACK = $(SRCD)/assembler/asm.c $(SRCD)/assembler/emit.c \
       $(SRCD)/compiler/codegen.c
VMSRC = $(SRCD)/vm/vm.c $(SRCD)/vm/jit.c $(SRCD)/vm/jit_x86.c $(SRCD)/vm/uring.c
LIBSRC = $(CORE) $(FRONT) $(BACK) $(VMSRC)
LIBOBJ = $(LIBSRC:$(SRCD)/%.c=$(BUILDDIR)/%.o)

# -mtune=native: scheduling hints only, no new instructions. do NOT
# use -march=native here — on big.LITTLE android it bakes big-core
# instructions in and the scheduler SIGILLs you on the little cores
HAVE_MTUNE := $(shell $(CC) -mtune=native -E -x c /dev/null >/dev/null 2>&1 && echo yes)
ifeq ($(HAVE_MTUNE),yes)
CFLAGS += -mtune=native
endif

# profile guided optimization for the VM: build an instrumented
# nanvm, let it run a few real programs, then recompile the vm with
# the profile. falls back to a plain build if llvm-profdata is missing
HAVE_LLVM_PROFDATA := $(shell command -v llvm-profdata 2>/dev/null)
PROFDATA = $(BUILDDIR)/nan.profdata
PROFIN   = examples/perf/bench.nan examples/basic/fib.nan \
           examples/memory/array.nan examples/basic/hello.nan \
           examples/basic/countdown.nan examples/basic/func.nan \
           examples/basic/jumpopt.nan examples/hardware/selfmod.nan \
           examples/hardware/mmio.nan examples/io/io.nan

.DEFAULT_GOAL = all

all: $(BINDIR)/nanac $(BINDIR)/nanasm $(BINDIR)/nanvm $(BINDIR)/nma $(BINDIR)/nanpkg

$(BINDIR)/nanpkg: src/tools/nanpkg.c $(LIBOBJ)
	@mkdir -p $(BINDIR)
	$(CC) $(CFLAGS) $(INC) src/tools/nanpkg.c $(LIBOBJ) -o $@

# ---- packages: static linking demo (math package + calc app) ----
pkg/calc/calc.nanb: pkg/calc/calc.nan pkg/calc/calc.link pkg/math/math.nan pkg/math/math.np $(BINDIR)/nanpkg
	./bin/nanpkg build pkg/calc/calc.nan -l pkg/calc/calc.link pkg/math -o pkg/calc/calc.nanb

pkgdemo: pkg/calc/calc.nanb
	@echo "3 and 7 through the math package:"; echo "3 7" | ./bin/nanvm pkg/calc/calc.nanb

$(BUILDDIR)/%.o: $(SRCD)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INC) -c $< -o $@

$(BUILDDIR)/pg/vm.o: $(SRCD)/vm/vm.c $(SRCD)/vm/vm.h $(SRCD)/vm/jit.h $(SRCD)/common/common.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INC) -fprofile-instr-generate -c $< -o $@

$(BUILDDIR)/nanvm-pgen: src/vm/main_nanvm.c $(filter-out $(BUILDDIR)/vm/vm.o,$(LIBOBJ)) $(BUILDDIR)/pg/vm.o
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INC) -fprofile-instr-generate src/vm/main_nanvm.c \
	      $(filter-out $(BUILDDIR)/vm/vm.o,$(LIBOBJ)) $(BUILDDIR)/pg/vm.o -o $@

$(PROFDATA): $(BUILDDIR)/nanvm-pgen $(PROFIN)
	rm -f $(BUILDDIR)/nan.profraw
	@for f in $(PROFIN); do \
	    LLVM_PROFILE_FILE=$(BUILDDIR)/nan.profraw ./$(BUILDDIR)/nanvm-pgen $$f </dev/null >/dev/null 2>&1 || true; \
	done
	llvm-profdata merge -output=$@ $(BUILDDIR)/nan.profraw
	@rm -f $(BUILDDIR)/nan.profraw

$(BUILDDIR)/pgo/vm.o: $(SRCD)/vm/vm.c $(SRCD)/vm/vm.h $(SRCD)/common/common.h $(PROFDATA)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INC) -fprofile-instr-use=$(PROFDATA) -c $(SRCD)/vm/vm.c -o $@

ifneq ($(HAVE_LLVM_PROFDATA),)
PGOBJ = $(BUILDDIR)/pgo/vm.o
$(BINDIR)/nanvm: src/vm/main_nanvm.c $(filter-out $(BUILDDIR)/vm/vm.o,$(LIBOBJ)) $(BUILDDIR)/pgo/vm.o
	@mkdir -p $(BINDIR)
	$(CC) $(CFLAGS) $(INC) src/vm/main_nanvm.c \
	      $(filter-out $(BUILDDIR)/vm/vm.o,$(LIBOBJ)) $(BUILDDIR)/pgo/vm.o -o $@
else
$(BINDIR)/nanvm: src/vm/main_nanvm.c $(LIBOBJ)
	@mkdir -p $(BINDIR)
	$(CC) $(CFLAGS) $(INC) src/vm/main_nanvm.c $(LIBOBJ) -o $@
endif

$(BINDIR)/nanac: src/compiler/main_nanac.c $(LIBOBJ)
	@mkdir -p $(BINDIR)
	$(CC) $(CFLAGS) $(INC) src/compiler/main_nanac.c $(LIBOBJ) -o $@

$(BINDIR)/nanasm: src/assembler/main_nanasm.c $(LIBOBJ)
	@mkdir -p $(BINDIR)
	$(CC) $(CFLAGS) $(INC) src/assembler/main_nanasm.c $(LIBOBJ) -o $@

$(BINDIR)/nma: src/tools/nma.c
	@mkdir -p $(BINDIR)
	$(CC) $(CFLAGS) src/tools/nma.c -o $@

# size-priority nanvm: smaller binary, somewhat slower dispatch
LIGHTOBJ = $(filter-out $(BUILDDIR)/vm/%,$(LIBOBJ))
light: $(LIGHTOBJ) src/vm/main_nanvm.c src/vm/vm.h
	@mkdir -p $(BINDIR)
	$(CC) -Os -std=c99 -Wall -Wextra -flto -s $(INC) src/vm/main_nanvm.c \
	      $(LIGHTOBJ) $(SRCD)/vm/vm.c $(SRCD)/vm/jit.c -o $(BINDIR)/nanvm-light
	@ls -la $(BINDIR)/nanvm-light

# ---- the Pascal compiler, written in NaN --------------------------------
#   pascal/pasc.nan   is pure numbers: a NaN program that compiles Pascal

pascal/pasc.nan: pascal/pasc.nma bin/nma
	./bin/nma $< -o $@

pascal/pasc.nanb: pascal/pasc.nan $(BINDIR)/nanasm
	./bin/nanasm $< -o $@

pascal: pascal/pasc.nanb
	@echo "Pascal compiler ready: ./bin/nanvm pascal/pasc.nanb < program.pas"

test: all
	./run_examples.sh

clean:
	rm -rf $(BUILDDIR) $(BINDIR) examples/*/*.nasm examples/*/*.nanb \
	       pascal/*.nan pascal/*.nanb

# ---- update: pull the latest NaN from github, rebuild, verify ----
# the toolchain updates itself the same way it was born: git, cc, pray
update:
	@echo "── NaN update ──"
	@git fetch origin 2>/dev/null || { echo "no network or no origin — are you even online?"; exit 1; }
	@n=$$(git rev-list --count HEAD..origin/main); \
	if [ "$$n" = "0" ]; then \
	    echo "already up to date ($$(git log --oneline -1 | head -c 60))"; \
	else \
	    echo "pulling $$n new commit(s)..."; \
	    git pull --ff-only origin main; \
	    $(MAKE) -s clean; \
	    $(MAKE) -s all pascal; \
	    ./run_examples.sh >/dev/null 2>&1 && echo "update complete — rebuilt, tested, ready" \
	        || echo "update assembled but the examples are pissed, check above"; \
	fi

.PHONY: all test light pascal update clean

# remove the old duplicate phony line if any
