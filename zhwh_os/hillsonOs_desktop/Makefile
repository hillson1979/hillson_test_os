# HillsonOS Desktop – Makefile
# Build: cd /mnt/f/hillson_test_os/zhwh_os/hillsonOs_desktop && make

# Keep plain `make` building the desktop ELF.  The explicit AI object rules
# below must not become GNU make's implicit default goal.
.DEFAULT_GOAL := all

CXX = g++
CC  = gcc
LD  = g++

TARGET_ARCH = -m32

CXXFLAGS = $(TARGET_ARCH) -g -O0 -Wall \
	-ffreestanding -nostdlib -nostdinc \
	-fno-builtin -fno-stack-protector \
	-fno-exceptions -fno-rtti \
	-fno-threadsafe-statics -fno-use-cxa-atexit \
	-fno-pic -mno-tls-direct-seg-refs \
	-mno-sse -mno-sse2 -mno-sse3 -mno-ssse3 \
	-mno-mmx -mno-3dnow -mno-avx \
	-mgeneral-regs-only

CFLAGS = $(TARGET_ARCH) -g -O0 -Wall \
	-ffreestanding -nostdlib -nostdinc \
	-fno-builtin -fno-builtin-memcpy -fno-builtin-memset \
	-fno-stack-protector -fno-pic \
	-fno-threadsafe-statics -mno-tls-direct-seg-refs

LDFLAGS = $(TARGET_ARCH) -nostdlib -static -T ts_cpp.ld

QT_DIR   = ../qt
USER_DIR = ../user
LVGL_DIR = ../lvgl
CHINESE_DIR = ../chinese
INC_DIR  = ../include

INCLUDES = -I./include -I. -I$(QT_DIR) -I$(QT_DIR)/include -I$(USER_DIR) -I$(INC_DIR) -I$(INC_DIR)/lvgl \
	-I$(CHINESE_DIR)/include -I$(LVGL_DIR)/source -I$(LVGL_DIR)/source/src \
	-I../ai/models/online/deepseek

# Shared OS compatibility objects
LIB_OBJS = $(USER_DIR)/libuser_nostart.o \
           $(LVGL_DIR)/string_compat.o \
           $(LVGL_DIR)/libgcc_compat.o \
	   $(CHINESE_DIR)/utf8.o \
	   $(CHINESE_DIR)/pinyin.o \
	   $(CHINESE_DIR)/pinyin_dict.o \
	   $(CHINESE_DIR)/font_lvgl_simsun.o \
	   $(CHINESE_DIR)/font_simsun_data.o

# Qt framework objects (compiled in qt/ directory)
QT_OBJS = $(QT_DIR)/cxx_runtime.o \
          $(QT_DIR)/qobject.o \
          $(QT_DIR)/qpainter.o \
          $(QT_DIR)/qwidget.o \
          $(QT_DIR)/qtextdocument.o \
          $(QT_DIR)/qtextedit.o \
          $(QT_DIR)/qkbdhillson_qws.o

# Desktop-private AI objects.  Do not share ../ai/agent/build/*.o with
# agent.elf: top-level make -j can build desktop and ai simultaneously, and
# the two targets use different CFLAGS. Sharing the same object paths lets
# concurrent compiler processes overwrite one another and can produce
# intermittent "corrupt symbol table" / desktop.elf link failures.
AI_AGENT_BUILD = build/ai_agent
AI_AGENT_OBJS = $(AI_AGENT_BUILD)/util.o $(AI_AGENT_BUILD)/memory.o \
	$(AI_AGENT_BUILD)/diagnostics.o $(AI_AGENT_BUILD)/orchestrator.o \
	$(AI_AGENT_BUILD)/ebpf.o $(AI_AGENT_BUILD)/remote.o \
	$(AI_AGENT_BUILD)/deepseek_api.o
DESKTOP_OBJS = qdesktop.o qdesktopwindow.o qtexteditorapp.o qusbmonitor.o qsysinfo.o qterminal.o qaiassistant.o desktop.o

# Build desktop-private copies of the native AI Agent implementation.
$(AI_AGENT_BUILD)/%.o: ../ai/agent/src/%.c ../ai/agent/include/agent.h
	@echo "[CC]  $<"
	@mkdir -p $(AI_AGENT_BUILD)
	@$(CC) $(CFLAGS) $(INCLUDES) -I../ai/agent/include -c $< -o $@

$(AI_AGENT_BUILD)/deepseek_api.o: ../ai/models/online/deepseek/deepseek_api.c ../ai/models/online/deepseek/deepseek_api.h
	@echo "[CC]  $<"
	@mkdir -p $(AI_AGENT_BUILD)
	@$(CC) $(CFLAGS) $(INCLUDES) -I../ai/agent/include -c $< -o $@


# ============================================================
#  Target
# ============================================================
all: desktop.elf

desktop.elf: $(QT_OBJS) $(DESKTOP_OBJS) $(AI_AGENT_OBJS) $(LIB_OBJS)
	@echo "[LD]  $@"
	@$(LD) $(LDFLAGS) -o $@ $^
	@cp desktop.elf ../iso/boot/

# --- Compile C++ ---
%.o: %.cpp
	@echo "[CXX] $<"
	@$(CXX) $(CXXFLAGS) $(INCLUDES) -c $< -o $@

# --- Compile C (OS libs) ---
$(USER_DIR)/libuser_nostart.o: $(USER_DIR)/libuser.c
	@echo "[CC]  $<"
	@$(CC) $(CFLAGS) -DLIBUSER_NO_START -I$(USER_DIR) -I$(INC_DIR) -c $< -o $@

$(LVGL_DIR)/string_compat.o: $(LVGL_DIR)/string_compat.c
	@echo "[CC]  $<"
	@$(CC) $(CFLAGS) $(INCLUDES) -c $< -o $@

$(LVGL_DIR)/libgcc_compat.o: $(LVGL_DIR)/libgcc_compat.c
	@echo "[CC]  $<"
	@$(CC) $(CFLAGS) $(INCLUDES) -I$(INC_DIR)/lvgl -c $< -o $@

$(CHINESE_DIR)/%.o: $(CHINESE_DIR)/%.c
	@echo "[CC]  $<"
	@$(CC) $(CFLAGS) $(INCLUDES) -c $< -o $@

clean:
	@echo "Cleaning..."
	@rm -f *.o *.elf $(AI_AGENT_OBJS) $(AI_INFERENCE_OBJS) \
		$(CHINESE_DIR)/utf8.o $(CHINESE_DIR)/font_lvgl_simsun.o $(CHINESE_DIR)/font_simsun_data.o
	@rm -f $(CHINESE_DIR)/pinyin.o $(CHINESE_DIR)/pinyin_dict.o
	@rmdir $(AI_AGENT_BUILD) 2>/dev/null || true

.PHONY: all clean
