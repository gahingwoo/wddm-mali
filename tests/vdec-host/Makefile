# The UMD's video backend (video/vdec.c) and the register builders with the
# fake decoder, on the host: every codec's test stream, the register files
# compared with vdpu383test --dxva-only's (reglog.md5, README.md). `make run`.
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -pthread

V = ../../video
L = $(V)/vdpu383/lib
P = ../../tools/windows/vdectest
D = ../data

LIB = $(L)/vdpu383_h264.c $(L)/vdpu381_h264.c $(L)/vdpu381_hevc.c $(L)/vdpu381_vp9.c $(L)/vdpu383_cabac.c $(L)/vdpu383_hevc.c $(L)/vdpu383_hevc_cabac.c \
      $(L)/vdpu383_vp9.c $(L)/vdpu383_vp9_probs.c $(L)/vdpu383_av1.c $(L)/vdpu383_av1_cdf.c \
      $(L)/vpu981_av1.c $(L)/vpu981_av1_cdf.c
PARSE = $(P)/h264parse.c $(P)/hevcparse.c $(P)/vp9parse.c $(P)/av1parse.c $(P)/md5.c

vdec-host: test.c fakekmd.c fakekmd.h $(V)/vdec.c $(V)/vdec.h $(V)/vdec_kmd.h $(V)/vdpu383/vdpu383_check.h $(LIB) $(PARSE)
	$(CC) $(CFLAGS) -o $@ test.c fakekmd.c $(V)/vdec.c $(LIB) $(PARSE)

# queues.c: which waits wait for which queued pictures; `make queues`, and
# once more with the thread sanitizer
vdec-queues: queues.c fakekmd.c fakekmd.h $(V)/vdec.c $(V)/vdec.h $(V)/vdec_kmd.h $(LIB) $(PARSE)
	$(CC) $(CFLAGS) -o $@ queues.c fakekmd.c $(V)/vdec.c $(LIB) $(PARSE)
vdec-queues-tsan: queues.c fakekmd.c fakekmd.h $(V)/vdec.c $(V)/vdec.h $(V)/vdec_kmd.h $(LIB) $(PARSE)
	$(CC) -O1 -g -fsanitize=thread -std=gnu11 -Wall -Wextra -pthread -o $@ queues.c fakekmd.c $(V)/vdec.c $(LIB) $(PARSE)
queues: vdec-queues vdec-queues-tsan
	./vdec-queues $(D)/testsrc-176x144-high.264
	./vdec-queues $(D)/testsrc-176x144-high.264 $(D)/testsrc-352x288-2tiles.av1.ivf
	@# without address space randomisation, which the sanitizer cannot take on ARM64
	TSAN_OPTIONS=halt_on_error=1 setarch -R ./vdec-queues-tsan $(D)/testsrc-176x144-high.264

# importers.c: maliwddm's list of who imported an export
vdec-importers: importers.c ../../drivers/maliwddm/vdecimporters.h
	$(CC) $(CFLAGS) -o $@ importers.c
importers: vdec-importers
	./vdec-importers

# errors.c: pictures that fail, and what is told of them; `make errors`
vdec-errors: errors.c fakekmd.c fakekmd.h $(V)/vdec.c $(V)/vdec.h $(V)/vdec_kmd.h $(LIB) $(PARSE)
	$(CC) $(CFLAGS) -o $@ errors.c fakekmd.c $(V)/vdec.c $(LIB) $(PARSE)
errors: vdec-errors
	./vdec-errors $(D)/testsrc-176x144-high.264 $(D)/testsrc-176x144-p0.ivf

# grey.c: a large size is tried before it is offered; `make grey`
vdec-grey: grey.c $(V)/vdec.c $(V)/vdec.h $(V)/vdec_kmd.h $(LIB)
	$(CC) $(CFLAGS) -o $@ grey.c $(V)/vdec.c $(LIB)
grey: vdec-grey
	./vdec-grey ok
	./vdec-grey fail
	./vdec-grey silent
	./vdec-grey grey.264
	@# FFmpeg decodes it to 4512x3008 samples of 128 (checked 2026-12-29)
	echo "d8e373db2bcc49da6d347430e527c03c  grey.264" | md5sum -c

# broken.c: the pictures of the same streams with their values replaced by
# edges and noise; `make broken` (RUNS pictures each, about a minute)
RUNS ?= 4000
vdec-broken: broken.c fakekmd.c fakekmd.h $(V)/vdec.c $(V)/vdec.h $(V)/vdec_kmd.h $(V)/vdpu383/vdpu383_check.h $(LIB) $(PARSE)
	$(CC) $(CFLAGS) -fno-sanitize-recover=all -o $@ broken.c fakekmd.c $(V)/vdec.c $(LIB) $(PARSE)

broken: vdec-broken
	@set -e; grep -v '^#' reglog.md5 | grep -v -- '--av1-synth' | while read s f m o; do \
	  ./vdec-broken $(D)/$$s $$o --runs $(RUNS); \
	done

# reglog.md5: one line per run, "stream frames md5 [options]".
run: vdec-host queues errors importers grey
	@echo "== --nv15"; ./vdec-host --nv15
	@set -e; grep -v '^#' reglog.md5 | while read s f m o; do \
	  echo "== $$s $$o"; ./vdec-host $(D)/$$s --frames $$f --reglog-md5 $$m $$o --log reglog-$$s.txt; \
	done
	@# zero copy (V3b): the same streams into a texture of the test's (not
	@# the RK3588 AV1 decoder's lines, --ip 981: no zero copy there yet)
	@set -e; grep -v '^#' reglog.md5 | while read s f m o; do \
	  case "$$o" in *981*) continue;; esac; \
	  echo "== $$s $$o --zero-copy"; ./vdec-host $(D)/$$s --frames $$f $$o --zero-copy --log zc-$$s.txt; \
	done
	@# a refused import asked again later, with a new export (video/vdec.c import_get)
	@# (10 bit is never decoded into a texture: no import to refuse)
	@set -e; grep -v '^#' reglog.md5 | grep -v -- '--ten-bit' | while read s f m o; do \
	  case "$$o" in *981*) continue;; esac; \
	  echo "== $$s $$o --zero-copy --import-fail 1"; \
	  ./vdec-host $(D)/$$s --frames $$f $$o --zero-copy --import-fail 1 --log zf-$$s.txt; \
	done
	@# textures with exactly the picture's rows rounded to 8 (Chromium's 1080)
	@set -e; grep -v '^#' reglog.md5 | while read s f m o; do \
	  case "$$o" in *981*) continue;; esac; \
	  echo "== $$s $$o --zero-copy --tex-rows-align 8"; \
	  ./vdec-host $(D)/$$s --frames $$f $$o --zero-copy --tex-rows-align 8 --log zr-$$s.txt; \
	done
	@# through maliwddm (C2): the same register files, then the refusals;
	@# zero copy, and an eviction while imported
	@set -e; grep -v '^#' reglog.md5 | while read s f m o; do \
	  echo "== $$s $$o --kmd"; \
	  ./vdec-host $(D)/$$s --frames $$f --reglog-md5 $$m $$o --kmd --log kmd-$$s.txt; \
	  case "$$o" in *981*) continue;; esac; \
	  case "$$o" in *--ten-bit*) echo "== $$s $$o --kmd --zero-copy"; \
	    ./vdec-host $(D)/$$s --frames $$f $$o --kmd --zero-copy --log kzc-$$s.txt; continue;; esac; \
	  echo "== $$s $$o --kmd --zero-copy --revoke-at 3"; \
	  ./vdec-host $(D)/$$s --frames $$f $$o --kmd --zero-copy --revoke-at 3 --log kzc-$$s.txt; \
	done

	@# the RK3588's AV1 decoder into the texture (UmdVideoAv1ZeroCopy): 0
	@# never, 1 where the rows are its, 2 also a texture with fewer; the
	@# eviction; the pictures it cannot place; a refused import
	@set -e; grep -v '^#' reglog.md5 | grep -- '--ip 981' | while read s f m o; do \
	  for z in "" "--av1-zero-copy 1" "--av1-zero-copy 2" "--av1-zero-copy 1 --tex-rows-align 8" \
	           "--av1-zero-copy 1 --tex-rows-align 8 --decoder-rows 300" "--av1-zero-copy 2 --tex-rows-align 8 --decoder-rows 300"; do \
	    echo "== $$s $$o --zero-copy $$z"; ./vdec-host $(D)/$$s --frames $$f $$o --zero-copy $$z --log z9-$$s.txt; \
	    ./vdec-host $(D)/$$s --frames $$f $$o --kmd --zero-copy $$z --log z9-$$s.txt; \
	  done; \
	  ./vdec-host $(D)/$$s --frames $$f $$o --kmd --zero-copy --av1-zero-copy 1 --revoke-at 3 --log z9-$$s.txt; \
	  ./vdec-host $(D)/$$s --frames $$f $$o --zero-copy --av1-zero-copy 1 --import-fail 1 --log z9-$$s.txt; \
	done
	@# large pictures going round 12 and 16 slices, as Media Foundation's: the
	@# decoder's own buffers for the references only (vdec.c take_over)
	@set -e; for o in "--mem-max 220" "--ip 381 --mem-max 220"; do \
	  for z in "" "--zero-copy" "--kmd --zero-copy" "--kmd --zero-copy --async" "--kmd --zero-copy --async --revoke-at 3" "--zero-copy --import-fail 1"; do \
	    for n in 12 16; do \
	      echo "== box-4500x3000-high.264 $$o $$z --slices $$n"; \
	      ./vdec-host $(D)/box-4500x3000-high.264 --frames 12 $$o $$z --slices $$n --log zl-box.txt; \
	    done; \
	  done; \
	done
	@# queued pictures (D3D10UMD_VDEC_ASYNC): H.264 into a texture through the
	@# KMD goes to the backend's worker; the same register files, an eviction
	@# while queued
	@set -e; grep -v '^#' reglog.md5 | while read s f m o; do \
	  case "$$o" in *981*) continue;; esac; \
	  echo "== $$s $$o --zero-copy --async"; \
	  ./vdec-host $(D)/$$s --frames $$f $$o --zero-copy --async --log za-$$s.txt; \
	  echo "== $$s $$o --kmd --zero-copy --async"; \
	  ./vdec-host $(D)/$$s --frames $$f $$o --kmd --zero-copy --async --log ka-$$s.txt; \
	  case "$$o" in *--ten-bit*) continue;; esac; \
	  echo "== $$s $$o --kmd --zero-copy --async --revoke-at 3"; \
	  ./vdec-host $(D)/$$s --frames $$f $$o --kmd --zero-copy --async --revoke-at 3 --log kar-$$s.txt; \
	done

clean:
	rm -f vdec-host vdec-broken vdec-queues vdec-queues-tsan vdec-errors vdec-importers vdec-grey grey.264 reglog-*.txt zl-*.txt zc-*.txt zf-*.txt zr-*.txt kmd-*.txt kzc-*.txt ka-*.txt kar-*.txt za-*.txt z9-*.txt vdec-host-reglog.txt
