# SPDX-License-Identifier: GPL-2.0-only
# The D3D11 video processor (docs/dev/VIDEO-PROCESSOR.md) on the host.
#
#   make run                 its colour matrices (video/vpcolor.h) against
#                            the definitions and against published numbers
#   make run-blit MESA=<patched Mesa tree>
#                            its drawing code and shaders (VideoBlit.cpp,
#                            VideoBlitShaders.c) in Mesa's TGSI interpreter
#
# MESA: the tree of mesa.yml with mesa-patches/*.patch applied.
MESA ?= ../../mesa
PYTHON ?= python3
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
W = -Wall -Wextra

F = $(MESA)/src/gallium/frontends/d3d10umd
A = $(MESA)/src/gallium/auxiliary
U = $(MESA)/src/util
P = ../../tools/windows/vdectest

DEFS = -D_GNU_SOURCE -DHAVE_PTHREAD -DHAVE_STRUCT_TIMESPEC -DHAVE_TIMESPEC_GET -DHAVE_ENDIAN_H \
       -DUTIL_ARCH_LITTLE_ENDIAN=1 -DUTIL_ARCH_BIG_ENDIAN=0 -DHAVE___BUILTIN_CLZ -DHAVE___BUILTIN_FFS \
       -DHAVE___BUILTIN_FFSLL -DHAVE___BUILTIN_CLZLL -DHAVE_FUNC_ATTRIBUTE_PACKED -DNDEBUG
INCS = -Igen -Icompat -I../.. -I$(MESA)/include -I$(MESA)/src -I$(MESA)/src/gallium/include -I$(A)

SRC = $(A)/tgsi/tgsi_ureg.c $(A)/tgsi/tgsi_exec.c $(A)/tgsi/tgsi_parse.c $(A)/tgsi/tgsi_info.c \
      $(A)/tgsi/tgsi_build.c $(A)/tgsi/tgsi_dump.c $(A)/tgsi/tgsi_iterate.c $(A)/tgsi/tgsi_strings.c \
      $(A)/tgsi/tgsi_util.c $(A)/tgsi/tgsi_scan.c $(A)/util/u_bitmask.c $(U)/half_float.c $(U)/u_math.c
COPY = VideoBlit.cpp VideoBlit.h VideoBlitShaders.c VideoBlitShaders.h

vp-host: test.c ../../video/vpcolor.h $(P)/vpmodel.h
	$(CC) $(CFLAGS) -std=gnu11 $(W) -o $@ test.c -lm

run: vp-host
	./vp-host

# Copied, so that their own directory's DriverIncludes.h is not found first.
vp-blit: blit.cpp $(addprefix $(F)/,$(COPY)) ../../video/vpcolor.h $(P)/vpmodel.h $(P)/vpcases.h $(SRC)
	mkdir -p gen/util/format gen/obj
	cd $(U)/format && $(PYTHON) u_format_table.py u_format.yaml --enums > $(CURDIR)/gen/util/format/u_format_gen.h
	cp $(addprefix $(F)/,$(COPY)) gen/
	cd gen/obj && for s in $(abspath $(SRC)); do $(CC) $(CFLAGS) -std=gnu11 -w -ffunction-sections -fdata-sections \
	  $(DEFS) $(foreach i,$(INCS),-I$(abspath $(patsubst -I%,%,$(i)))) -c $$s || exit 1; done
	$(CC) $(CFLAGS) -std=gnu11 $(W) $(DEFS) $(INCS) -c -o gen/obj/VideoBlitShaders.o gen/VideoBlitShaders.c
	$(CXX) $(CFLAGS) -std=gnu++20 -Wall $(DEFS) $(INCS) -c -o gen/obj/blit.o blit.cpp
	$(CXX) $(CFLAGS) -o $@ gen/obj/*.o -Wl,--gc-sections -lm -lpthread

run-blit: vp-blit
	./vp-blit
	./vp-blit --mali

clean:
	rm -rf vp-host vp-blit gen

.PHONY: run run-blit clean
