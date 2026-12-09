# Build statically linked RV64 Linux binaries for gem5 SE mode.
#   make            -> RISC-V binaries in bin/
#   make native     -> host binaries in native/ (quick correctness check)
CC      = riscv64-linux-gnu-gcc   # make's built-in CC=cc would defeat ?=
CFLAGS  = -O2 -static -march=rv64gc -mabi=lp64d -Wall
PROGS   = conflict stream matmul ptrchase qsort_int

all: $(addprefix bin/,$(PROGS))
bin/%: %.c common.h
	@mkdir -p bin
	$(CC) $(CFLAGS) -o $@ $<

native: $(addprefix native/,$(PROGS))
native/%: %.c common.h
	@mkdir -p native
	gcc -O2 -Wall -o $@ $<

clean:
	rm -rf bin native
.PHONY: all native clean
