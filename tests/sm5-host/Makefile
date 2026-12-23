# SPDX-License-Identifier: GPL-2.0-only
# Shader model 5 compute shaders through the D3D11 frontend's translator
# (mesa-patches/0123) and Mesa's TGSI interpreter, on the host.
#
#   make run MESA=<patched Mesa tree> TPF=<directory>
#
# MESA: the Mesa tree of mesa.yml with mesa-patches/*.patch applied (its
# src/gallium/{auxiliary,include,frontends/d3d10umd}, src/util, src/c11,
# src/compiler and include). TPF: a directory with the Windows SDK's
# d3d11TokenizedProgramFormat.hpp ("make header" fetches it from
# Microsoft's wdkmetadata repository into ./tpf).
MESA ?= ../../mesa
TPF ?= tpf
PYTHON ?= python3
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer

WDK_REV = 35944fe2b452c1a6bddd04d621ef7a42e9e7b6c5
WDK_URL = https://raw.githubusercontent.com/microsoft/wdkmetadata/$(WDK_REV)/generation/WDK/IdlHeaders/um

F = $(MESA)/src/gallium/frontends/d3d10umd
A = $(MESA)/src/gallium/auxiliary
U = $(MESA)/src/util

DEFS = -D_GNU_SOURCE -DHAVE_PTHREAD -DHAVE_STRUCT_TIMESPEC -DHAVE_TIMESPEC_GET -DHAVE_ENDIAN_H \
       -DUTIL_ARCH_LITTLE_ENDIAN=1 -DUTIL_ARCH_BIG_ENDIAN=0 -DHAVE___BUILTIN_CLZ -DHAVE___BUILTIN_FFS \
       -DHAVE___BUILTIN_FFSLL -DHAVE___BUILTIN_CLZLL -DHAVE_FUNC_ATTRIBUTE_PACKED -DNDEBUG
INCS = -Icompat -I$(TPF) -Igen -Igen/util/format -I$(F) -I$(MESA)/include -I$(MESA)/src \
       -I$(MESA)/src/gallium/include -I$(A)

SRC = test.c $(F)/ShaderParse.c $(F)/ShaderTGSI.c \
      $(A)/tgsi/tgsi_ureg.c $(A)/tgsi/tgsi_exec.c $(A)/tgsi/tgsi_parse.c $(A)/tgsi/tgsi_info.c \
      $(A)/tgsi/tgsi_build.c $(A)/tgsi/tgsi_dump.c $(A)/tgsi/tgsi_iterate.c $(A)/tgsi/tgsi_strings.c \
      $(A)/tgsi/tgsi_util.c $(A)/tgsi/tgsi_scan.c $(A)/util/u_bitmask.c $(U)/half_float.c

sm5-host: $(SRC) gen/util/format/u_format_gen.h
	$(CC) $(CFLAGS) -std=gnu11 -w -ffunction-sections -fdata-sections $(DEFS) $(INCS) -o $@ $(SRC) \
	  -Wl,--gc-sections -lm -lpthread

gen/util/format/u_format_gen.h:
	mkdir -p gen/util/format
	cd $(U)/format && $(PYTHON) u_format_table.py u_format.yaml --enums > $(CURDIR)/$@

header:
	mkdir -p tpf
	curl -sfL -o tpf/d3d11TokenizedProgramFormat.hpp $(WDK_URL)/d3d11TokenizedProgramFormat.hpp

run: sm5-host
	./sm5-host

clean:
	rm -rf sm5-host gen tpf

.PHONY: header run clean
