DEVKITPRO   := C:/devkitPro
DEVKITARM   := $(DEVKITPRO)/devkitARM
LIBCTRU     := $(DEVKITPRO)/libctru
TOOLS_BIN   := $(DEVKITPRO)/tools/bin

CC          := $(DEVKITARM)/bin/arm-none-eabi-gcc.exe
CXX         := $(DEVKITARM)/bin/arm-none-eabi-g++.exe
AS          := $(DEVKITARM)/bin/arm-none-eabi-gcc.exe
3DSXTOOL    := $(TOOLS_BIN)/3dsxtool.exe
PICASSO     := $(TOOLS_BIN)/picasso.exe
BIN2S       := $(TOOLS_BIN)/bin2s.exe

ROOT        := ../..
BUILD_DIR   := $(ROOT)/build-3ds
OBJ_DIR     := $(BUILD_DIR)/obj

LANG        ?= jp
TEST_AUTO_FMV ?= 0
TEST_HW_LOG ?= 0
ARCH        := -march=armv6k -mtune=mpcore -mfpu=vfp -mfloat-abi=hard
COMMON_DEF  := -D__3DS__ -DNEW3DS
ifeq ($(LANG),en)
COMMON_DEF  += -DLANG_EN
endif
ifeq ($(TEST_AUTO_FMV),1)
COMMON_DEF  += -DTEST_AUTO_FMV
endif
ifeq ($(TEST_HW_LOG),1)
COMMON_DEF  += -DTEST_HW_LOG
endif
INCLUDES    := -Iinclude/psx_sdk -Iinclude -Igenerated -I$(ROOT)/include -I$(LIBCTRU)/include

CFLAGS_BASE := $(ARCH) $(COMMON_DEF) -g -O2 -ffunction-sections -fdata-sections $(INCLUDES)
CFLAGS_GAME := $(CFLAGS_BASE) -std=gnu89 -Wno-implicit-function-declaration -Wno-pointer-sign -Wno-incompatible-pointer-types -fno-strict-aliasing
CFLAGS_PAL  := $(filter-out -O2,$(CFLAGS_BASE)) -O3 -std=gnu11 -Wall -Wextra

LDFLAGS     := $(ARCH) -specs=3dsx.specs -Wl,--wrap=main -Wl,--wrap=free -Wl,--wrap=AllocHeapBlock -Wl,--wrap=InitHeapArea -Wl,--wrap=PollCdRequest -Wl,--wrap=rand -Wl,--wrap=EndFrame -Wl,--gc-sections -Wl,--allow-multiple-definition
LIBS        := -L$(LIBCTRU)/lib -lcitro3d -lctru -lm

GAME_SRCS   := $(wildcard $(ROOT)/src/*.c)
NITRBS_C    := $(ROOT)/src/lib/nitrbs/INIT.c
PAL_SRCS    := $(wildcard src/*.c)
ASM_SRCS    := generated/asm_data_3ds.S

GAME_OBJS   := $(patsubst $(ROOT)/src/%.c,$(OBJ_DIR)/game/%.o,$(GAME_SRCS))
NITRBS_OBJ  := $(OBJ_DIR)/game/nitrbs_INIT.o
PAL_OBJS    := $(patsubst src/%.c,$(OBJ_DIR)/pal/%.o,$(PAL_SRCS))
ASM_OBJS    := $(OBJ_DIR)/gen/asm_data_3ds.o
SHADER_OBJ  := $(OBJ_DIR)/gen/vshader_shbin.o

ALL_OBJS    := $(GAME_OBJS) $(NITRBS_OBJ) $(PAL_OBJS) $(ASM_OBJS) $(SHADER_OBJ)

TARGET_ELF  := $(BUILD_DIR)/lain.elf
TARGET_3DSX := $(BUILD_DIR)/lain.3dsx

.PHONY: all clean

all: $(TARGET_3DSX)

$(TARGET_3DSX): $(TARGET_ELF)
	$(3DSXTOOL) $< $@

$(TARGET_ELF): $(ALL_OBJS)
	$(CC) $(ALL_OBJS) $(LDFLAGS) $(LIBS) -o $@

$(OBJ_DIR)/game/%.o: $(ROOT)/src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_GAME) -c $< -o $@

$(NITRBS_OBJ): $(NITRBS_C)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_GAME) -c $< -o $@

$(OBJ_DIR)/pal/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_PAL) -c $< -o $@

$(OBJ_DIR)/gen/%.o: generated/%.S
	@mkdir -p $(dir $@)
	$(AS) $(ARCH) -c $< -o $@

$(SHADER_OBJ): shaders/vshader.v.pica
	@mkdir -p $(dir $@)
	$(PICASSO) -o $(BUILD_DIR)/vshader.shbin $<
	$(BIN2S) $(BUILD_DIR)/vshader.shbin > $(BUILD_DIR)/vshader_shbin.s
	$(AS) $(ARCH) -c $(BUILD_DIR)/vshader_shbin.s -o $@

clean:
	rm -rf $(BUILD_DIR)
