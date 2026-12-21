# Spotykach Cosmos — Drifting Memory Station Firmware
# Standalone alternative firmware for the Synthux Academy Spotykach

ifeq ($(DEBUG), 1)
C_DEFS += -DINFS_LOG=1
endif

ifeq ($(DIAG), 1)
C_DEFS += -DCOSMOS_DIAG=1
endif

ifeq ($(BENCH), 1)
C_DEFS += -DCOSMOS_DIAG=1 -DCOSMOS_BENCH=1
endif

USE_FATFS = 1

TARGET = spotykach-cosmos
CPP_STANDARD = -std=c++17

LIBDAISY_DIR = lib/libDaisy
DAISYSP_DIR = lib/DaisySP
CMSIS_DSP_SRC_DIR = ${LIBDAISY_DIR}/Drivers/CMSIS-DSP/Source

# Daisy Bootloader - SRAM Linkage
APP_TYPE = BOOT_SRAM
LDSCRIPT = alt_sram.lds
BOOT_BIN = bootloader-spotykach-v2.bin

C_INCLUDES = -Isrc/ -Ilib/ \
	-I$(LIBDAISY_DIR)/Middlewares/Patched/ST/STM32_USB_Device_Library/Class/CDC/Inc
C_USER_FLAGS = -ffast-math
C_DEFS += -DINFS_LOG_TARGET=daisy::LOGGER_EXTERNAL

LDFLAGS += -Wl,--no-warn-rwx-segments

CPP_SOURCES = \
	main.cpp \
	app.cpp \
	$(wildcard src/cosmos/*.cpp) \
	$(wildcard src/dsp/*.cpp) \
	$(wildcard src/hw/*.cpp) \
	$(wildcard src/memory/*.cpp) \
	$(wildcard src/ui/*.cpp)

SYSTEM_FILES_DIR = $(LIBDAISY_DIR)/core
include $(SYSTEM_FILES_DIR)/Makefile

libs:
	cd $(LIBDAISY_DIR) && $(MAKE)
	cd $(DAISYSP_DIR) && $(MAKE)

clean-libs:
	cd $(LIBDAISY_DIR) && $(MAKE) clean
	cd $(DAISYSP_DIR) && $(MAKE) clean

# Native Linux C++17 ASan/UBSan DSP verification & WAV demo renderer
HOST_CXX ?= g++
test:
	mkdir -p build
	$(HOST_CXX) -std=c++17 -O2 -g -DCOSMOS_UNIT_TEST -fsanitize=address,undefined \
		-Itests/stub -Isrc -I$(DAISYSP_DIR)/Source \
		tests/test_cosmos.cpp \
		$(wildcard src/cosmos/*.cpp) \
		src/dsp/hann.cpp src/dsp/biquad.cpp src/dsp/filter.cpp src/dsp/bbd_chorus.cpp \
		-o build/test_cosmos
	./build/test_cosmos

test-fast:
	mkdir -p build
	$(HOST_CXX) -std=c++17 -O2 -DCOSMOS_UNIT_TEST \
		-Itests/stub -Isrc -I$(DAISYSP_DIR)/Source \
		tests/test_cosmos.cpp \
		$(wildcard src/cosmos/*.cpp) \
		src/dsp/hann.cpp src/dsp/biquad.cpp src/dsp/filter.cpp src/dsp/bbd_chorus.cpp \
		-o build/test_cosmos_fast
	./build/test_cosmos_fast
