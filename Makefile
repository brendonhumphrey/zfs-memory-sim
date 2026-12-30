# make            both flavours of the simulator, optimised (macOS or Linux)
# make INTEL=1    an Intel Mac: 4K pages, and the SPL's x86 code
# make SAN=thread (or address) instrumented builds in build/<name>-<san>
SPL	?= openzfs-fork
PIN	:= db8b02fcd867455d3b6e43f0a776b2f09a8401de
SAN	?=
NAME	?=
DEBUG	?=
INTEL	?=
OS	:= $(shell uname -s)
B	:= build$(if $(INTEL),-intel)$(if $(NAME),-$(NAME))$(if $(SAN),-$(SAN))$(if $(DEBUG),-debug)
OPT	:= $(if $(SAN),-O1 -fsanitize=$(SAN),-O2) $(if $(DEBUG),-DDEBUG -DZFS_DEBUG -DMACOS_ASSERT_SHOULD_PANIC,-DNDEBUG)
INC	:= $(B)/inc
CFLAGS	:= -g -std=gnu11 $(OPT) -I$(INC) -Ishim -Isim
# macOS 15+ puts ABD chunks in IOMallocData; older systems use the buckets.
ifeq ($(OS),Darwin)
CC	:= xcrun clang$(if $(INTEL), -arch x86_64)
NEW	:= -mmacosx-version-min=15.0
OLD	:= -mmacosx-version-min=14.4
else
# linux/ stands in for the few macOS headers and calls the simulator uses.
CC	:= cc
CFLAGS	+= -Ilinux -include compat.h $(if $(INTEL),,-D__arm64__) -fno-pie \
	   -DMAC_OS_X_VERSION_10_13=101300 -Wno-unused-result
NEW	:= -DMAC_OS_X_VERSION_MIN_REQUIRED=150000
OLD	:= -DMAC_OS_X_VERSION_MIN_REQUIRED=140400
LIBS	:= -no-pie -rdynamic -lpthread -lm
endif
# -I works only on a version with the tunable (patches/14-reap-interval.patch).
CFLAGS	+= $(if $(shell grep -l kmem_reap_interval_ms $(SPL)/module/os/macos/spl/spl-kmem.c 2>/dev/null),-DHAVE_REAP_INTERVAL)
# And -S on one with patches/15-release-pressure.patch as well.
CFLAGS	+= $(if $(shell grep -l spl_abd_release_pressure $(SPL)/module/os/macos/spl/spl-seg_kmem.c 2>/dev/null),-DHAVE_RELEASE_PRESSURE)
CFLAGS	+= $(if $(INTEL),-DSIM_INTEL) -include shim/shim.h -fno-omit-frame-pointer
WARN	:= -Wall -Wno-format -Wno-sign-compare
# The kernel's sources aren't warning-free outside a kernel build.
SPLFLAGS := $(CFLAGS) -fgnu89-inline -DSPL_HARNESS_ALLOCATOR -w
S	:= $(SPL)/module/os/macos/spl
ARC	:= $(SPL)/module/zfs/arc.c $(SPL)/module/os/macos/zfs/arc_os.c
REAL	:= kmem.h kmem_impl.h vmem.h vmem_impl.h seg_kmem.h list.h debug.h \
	   sysmacros.h
OBJS	:= spl-kmem.o spl-vmem.o spl-seg_kmem.o spl-list.o avl.o \
	   spl_shim.o xnu_sim.o xnu_vm.o arc_real.o load.o

all: $(B)/splbench $(B)/splbench-legacy

$(B)/new/%.o: FLAVOUR := $(NEW)
$(B)/old/%.o: FLAVOUR := $(OLD)

$(B)/splbench: $(addprefix $(B)/new/,$(OBJS))
	$(CC) $(CFLAGS) $(NEW) -o $@ $^ $(LIBS)
$(B)/splbench-legacy: $(addprefix $(B)/old/,$(OBJS))
	$(CC) $(CFLAGS) $(OLD) -o $@ $^ $(LIBS)

# ZFS's own ARC sizing and reclaim functions, lifted out of the fork.
$(INC)/arc_real.inc: $(ARC) tools/arc-extract.sh $(INC)/.done
	sh tools/arc-extract.sh $(SPL) $@
$(B)/new/arc_real.o $(B)/old/arc_real.o: $(INC)/arc_real.inc

$(INC)/.done: | $(SPL)
	mkdir -p $(INC)/sys $(B)/new $(B)/old
	for h in $(REAL); do \
	    ln -sf $(abspath $(SPL))/include/os/macos/spl/sys/$$h $(INC)/sys/; \
	done
	ln -sf $(abspath $(SPL))/include/sys/avl.h $(INC)/sys/
	ln -sf $(abspath $(SPL))/include/sys/avl_impl.h $(INC)/sys/
	touch $@

define rules
$(B)/$(1)/spl-%.o: $(S)/spl-%.c shim/shim.h $(INC)/.done
	$$(CC) $$(SPLFLAGS) $$(FLAVOUR) -c -o $$@ $$<
$(B)/$(1)/avl.o: $(SPL)/module/avl/avl.c shim/shim.h $(INC)/.done
	$$(CC) $$(SPLFLAGS) $$(FLAVOUR) -c -o $$@ $$<
$(B)/$(1)/%.o: sim/%.c shim/shim.h sim/sim.h $(INC)/.done
	$$(CC) $$(CFLAGS) $$(WARN) $$(FLAVOUR) -c -o $$@ $$<
$(B)/$(1)/%.o: load/%.c shim/shim.h sim/sim.h $(INC)/.done
	$$(CC) $$(CFLAGS) $$(WARN) $$(FLAVOUR) -c -o $$@ $$<
endef
$(eval $(call rules,new))
$(eval $(call rules,old))

# The sources arrive with the clone; without this a first make can't find them.
$(patsubst %,$(S)/spl-%.c,kmem vmem seg_kmem list) $(SPL)/module/avl/avl.c $(ARC): | $(SPL)

$(SPL):
	git clone https://github.com/openzfsonosx/openzfs-fork.git $@
	git -C $@ checkout $(PIN)

clean:
	rm -rf build build-*
.PHONY: all clean
