# maliwddm's HDMI audio arithmetic (drivers/maliwddm/hdmi_audio_calc.c) on the host. `make run`.
CFLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -std=gnu11 -Wall -Wextra -Werror
S = ../../drivers/maliwddm

hdmi-audio-host: test.c $(S)/hdmi_audio_calc.c $(S)/hdmi_audio_calc.h
	$(CC) $(CFLAGS) -o $@ test.c $(S)/hdmi_audio_calc.c

run: hdmi-audio-host
	./hdmi-audio-host

clean:
	rm -f hdmi-audio-host
