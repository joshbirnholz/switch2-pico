# Host unit tests for the hardware independent modules.
CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -Wno-unused-parameter -O1 -g
SRC = ../core/src
# Drop unused functions; Apple's linker has its own name for it.
ifeq ($(shell uname -s),Darwin)
GC_SECTIONS = -Wl,-dead_strip
else
GC_SECTIONS = -Wl,--gc-sections
endif
OBJS = test_main.c $(SRC)/hd_rumble.c $(SRC)/s2_proto.c $(SRC)/mapping.c $(SRC)/ds5.c $(SRC)/x360.c $(SRC)/gc_adapter.c $(SRC)/sinput.c $(SRC)/mode_select.c $(SRC)/battery.c $(SRC)/bonds.c $(SRC)/profiles.c $(SRC)/joycon.c

run: test_settings_reply test_runner test_usb_lifecycle test_usb_audio2 test_usb_audio2_speaker test_headset_jack test_pause_wake test_mic_test test_mic_api test_settings_storage test_ns2pro test_ns2pro_speaker ns2pro_dump
	./test_settings_reply
	./test_runner
	./test_usb_lifecycle
	./test_usb_audio2
	./test_usb_audio2_speaker
	./test_headset_jack
	./test_pause_wake
	./test_mic_test
	./test_mic_api
	./test_settings_storage
	./test_ns2pro
	./test_ns2pro_speaker
	node test_profile_files.mjs
	node test_usb_ids.mjs
	python3 test_audio_preflight.py
	python3 test_decky_update.py
	python3 test_softdevice_uf2.py
	python3 test_decky_mic.py
	python3 test_decky_udev.py
	python3 test_decky_sinput.py
	python3 test_decky_ns2pro.py

test_runner: $(OBJS) $(wildcard $(SRC)/*.h)
	$(CC) $(CFLAGS) -I$(SRC) -o $@ $(OBJS) -lm

test_usb_lifecycle: test_usb_lifecycle.c stubs/tusb.h $(SRC)/app_core.c $(SRC)/web_api.c $(wildcard $(SRC)/*.h)
	$(CC) $(CFLAGS) -D_POSIX_C_SOURCE=200809L -ffunction-sections -fdata-sections -Istubs -I$(SRC) $(GC_SECTIONS) -o $@ $< -lm

test_usb_audio2: test_usb_audio2.c $(SRC)/usb_audio2.c $(SRC)/usb_audio2.h
	$(CC) $(CFLAGS) -DS2_HEADSET_MIC=1 -I$(SRC) -o $@ test_usb_audio2.c $(SRC)/usb_audio2.c

test_usb_audio2_speaker: test_usb_audio2.c $(SRC)/usb_audio2.c $(SRC)/usb_audio2.h
	$(CC) $(CFLAGS) -DS2_HEADSET_MIC=0 -I$(SRC) -o $@ test_usb_audio2.c $(SRC)/usb_audio2.c

test_headset_jack: test_headset_jack.c $(SRC)/s2_link.c $(SRC)/s2_proto.c $(wildcard $(SRC)/*.h)
	$(CC) $(CFLAGS) -D_DEFAULT_SOURCE -ffunction-sections -fdata-sections -I$(SRC) $(GC_SECTIONS) -o $@ test_headset_jack.c $(SRC)/s2_proto.c -lm

test_pause_wake: test_pause_wake.c $(SRC)/s2_link.c $(wildcard $(SRC)/*.h)
	$(CC) $(CFLAGS) -D_DEFAULT_SOURCE -ffunction-sections -fdata-sections -I$(SRC) $(GC_SECTIONS) -o $@ test_pause_wake.c -lm

test_mic_test: test_mic_test.c $(SRC)/mic_test.c $(SRC)/mic_test.h
	$(CC) $(CFLAGS) -DS2_HEADSET_MIC=1 -I$(SRC) -o $@ test_mic_test.c $(SRC)/mic_test.c

test_mic_api: test_mic_api.c $(SRC)/web_api.c $(SRC)/mic_test.c $(SRC)/profiles.c $(SRC)/mapping.c $(SRC)/mode_select.c $(wildcard $(SRC)/*.h)
	$(CC) $(CFLAGS) -D_DEFAULT_SOURCE -DS2_HEADSET_MIC=1 -ffunction-sections -fdata-sections -I$(SRC) $(GC_SECTIONS) -o $@ test_mic_api.c $(SRC)/mic_test.c $(SRC)/profiles.c $(SRC)/mapping.c $(SRC)/mode_select.c -lm

clean:
	rm -f test_settings_reply test_runner test_usb_lifecycle test_usb_audio2 test_usb_audio2_speaker test_headset_jack test_pause_wake test_mic_test test_mic_api test_settings_storage test_ns2pro test_ns2pro_speaker ns2pro_dump

.PHONY: run clean

test_settings_storage: test_settings_storage.c $(SRC)/settings.c $(SRC)/profiles.c $(SRC)/mapping.c $(SRC)/mode_select.c $(SRC)/bonds.c $(wildcard $(SRC)/*.h)
	$(CC) $(CFLAGS) -ffunction-sections -fdata-sections -I$(SRC) $(GC_SECTIONS) -o $@ $< $(SRC)/profiles.c $(SRC)/mapping.c $(SRC)/mode_select.c $(SRC)/bonds.c -lm

NS2PRO_SRC = test_ns2pro.c $(SRC)/ns2pro.c $(SRC)/usb_audio1.c $(SRC)/hd_rumble.c $(SRC)/s2_proto.c $(SRC)/mapping.c $(SRC)/mode_select.c $(SRC)/profiles.c

test_ns2pro: $(NS2PRO_SRC) $(wildcard $(SRC)/*.h)
	$(CC) $(CFLAGS) -DS2P_NS2PRO_HOST_TEST -DS2_HEADSET_MIC=1 -ffunction-sections -fdata-sections -I$(SRC) $(GC_SECTIONS) -o $@ $(NS2PRO_SRC) -lm

test_ns2pro_speaker: $(NS2PRO_SRC) $(wildcard $(SRC)/*.h)
	$(CC) $(CFLAGS) -DS2P_NS2PRO_HOST_TEST -DS2_HEADSET_MIC=0 -ffunction-sections -fdata-sections -I$(SRC) $(GC_SECTIONS) -o $@ $(NS2PRO_SRC) -lm

ns2pro_dump: ns2pro_dump.c $(SRC)/ns2pro.c $(SRC)/mapping.c $(SRC)/s2_proto.c $(wildcard $(SRC)/*.h)
	$(CC) $(CFLAGS) -DS2P_NS2PRO_HOST_TEST -ffunction-sections -fdata-sections -I$(SRC) $(GC_SECTIONS) -o $@ ns2pro_dump.c $(SRC)/ns2pro.c $(SRC)/mapping.c $(SRC)/s2_proto.c $(SRC)/hd_rumble.c $(SRC)/mode_select.c $(SRC)/profiles.c -lm

SETTINGS_REPLY_SRC = test_settings_reply.c $(SRC)/settings.c $(SRC)/profiles.c $(SRC)/mapping.c $(SRC)/mode_select.c $(SRC)/bonds.c $(SRC)/usb_mode.c

test_settings_reply: $(SETTINGS_REPLY_SRC) $(SRC)/web_api.c $(wildcard $(SRC)/*.h)
	$(CC) $(CFLAGS) -D_POSIX_C_SOURCE=200809L -ffunction-sections -fdata-sections -I$(SRC) $(GC_SECTIONS) -o $@ $(SETTINGS_REPLY_SRC) -lm
