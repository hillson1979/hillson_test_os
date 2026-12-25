# 编译器设置
CC = gcc
AS = gcc
LD = gcc  # 使用gcc进行链接
OBJCOPY = objcopy

# 目标架构
TARGET_ARCH = -m32

# 编译选项
CFLAGS = $(TARGET_ARCH) -g -O0 -Wall -ffreestanding -nostdlib -nostdinc -fno-builtin -fno-stack-protector \
         -mno-sse -mno-sse2 -mno-sse3 -mno-ssse3 -mno-mmx -mno-3dnow -mno-red-zone \
         -mno-avx -mno-pclmul -mno-aes \
         -fno-math-errno -fno-rounding-math -fno-signaling-nans \
         -mgeneral-regs-only  # 强制只使用通用寄存器，禁用 XMM/YMM 寄存器
ASFLAGS = $(TARGET_ARCH)
GRAPH_ENABLE_SELFTEST ?= 0
CFLAGS += -DGRAPH_ENABLE_SELFTEST=$(GRAPH_ENABLE_SELFTEST)
LDFLAGS = $(TARGET_ARCH) -nostdlib -static -T linker/os.ld -Wl,-Map=kernel.map

# 包含目录
INCLUDES = -I./include -I./include/fs -I./graph/include -I./graph/framebuffer/include

# Native graphics foundation. OpenGL and Minecraft remain user-space targets.
# 源文件
C_SOURCES = kernel.c printf.c vga.c pci.c kmalloc_early.c mm/buddy.c mm/pmm.c mm/kmalloc.c mm/user_vm.c string.c highmem_mapping.c hardware_highmem.c madt_parser.c lapic.c ioapic.c page.c acpi.c mp.c segment.c interrupt.c mm.c task.c sched.c llist.c signal.c userboot.c syscall.c multiboot2.c pci_msi.c msi_test.c klog.c ebpf/ebpf_kernel.c
C_SOURCES += graph/src/graph.c graph/src/context.c graph/src/window.c graph/src/system.c graph/src/selftest.c graph/backends/framebuffer_backend.c
C_SOURCES += proc/new.c proc/fork.c proc/exec.c proc/spawn.c proc/exit.c proc/tty.c  # process lifecycle and terminal queues
C_SOURCES += driver/keyboard.c  # 添加键盘驱动
C_SOURCES += driver/vbe.c  # 添加 VBE 驱动
C_SOURCES += driver/gpu/intel_gpu.c  # Intel HD 620 safe PCI probe
C_SOURCES += driver/gpu/intel_mmio.c # Intel MMIO read-only probe
C_SOURCES += driver/gpu/amd_gpu.c  # AMD display device safe PCI probe
C_SOURCES += driver/uart.c  # 添加串口驱动
C_SOURCES += driver/netdebug.c  # 添加以太网调试接口
C_SOURCES += driver/printer/printer.c  # 网络打印机公共驱动层
C_SOURCES += driver/printer/printer_log.c  # printer diagnostics over UDP :9999
C_SOURCES += driver/printer/discovery.c  # mDNS/DNS-SD printer discovery
C_SOURCES += driver/printer/hp_laserjet_mfp_m30w/hp_laserjet_mfp_m30w.c  # HP M30w 型号驱动
C_SOURCES += driver/printer/hp_laserjet_mfp_m30w/hp_m30w_ipp.c  # HP M30w IPP transport/test page
C_SOURCES += driver/printer/hp_laserjet_mfp_m30w/hp_m30w_pwg.c  # HP M30w PWG Raster encoder
C_SOURCES += driver/usb/usb_hcd.c  # USB HCD
C_SOURCES += driver/usb/usb_ehci.c # EHCI driver
C_SOURCES += driver/usb/usb_log.c  # USB debug log
C_SOURCES += driver/usb/usb_fat32_write.c # FAT32 file write
C_SOURCES += driver/usb/usb_msc.c  # USB Mass Storage Class wrapper
C_SOURCES += driver/usb/usb_msd.c  # USB Mass Storage Device (SCSI)
C_SOURCES += driver/usb/usb.c      # USB core
C_SOURCES += driver/usb/usb_xhci.c # XHCI driver
C_SOURCES += driver/usb/usb_mouse.c # USB mouse
C_SOURCES += driver/usb/usb_mouse_interrupt.c # USB mouse interrupt mode
# CherryUSB files removed — directory does not exist
# C_SOURCES += driver/cherryusb/cherryusb_hid_mouse.c
# C_SOURCES += driver/cherryusb/core/usbh_core.c
# C_SOURCES += driver/cherryusb/class/hid/usbh_hid.c
# C_SOURCES += driver/cherryusb/class/hid/umouse.c
# C_SOURCES += driver/cherryusb/port/hillson_hcd.c
# C_SOURCES += driver/cherryusb/port/uhci/usb_hc_uhci.c
C_SOURCES += driver/usb/usb_uhci.c     # UHCI controller
C_SOURCES += driver/usb/usb_hci_stubs.c  # OHCI stubs
C_SOURCES += driver/usb/usb_hid.c     # HID class driver
C_SOURCES += driver/usb/usb_keytable.c # USB HID keycode table
C_SOURCES += driver/usb/usb_hub.c      # USB hub driver
# Deferred: UHCI, OHCI, ioctl
# C_SOURCES += driver/usb/usb_uhci2.c
# C_SOURCES += driver/usb/usb_ohci.c
# C_SOURCES += driver/usb/usb_ioctl.c
C_SOURCES += driver/ps2mouse.c  # 添加 PS/2 鼠标驱动
# C_SOURCES += mm/slab.c    # Slab分配器 (需要先验证USB枚举)
# C_SOURCES += mm/kmalloc.c  # kmalloc (复用了kmalloc_early)
C_SOURCES += mm/test_memory.c  # 启用内存测试
C_SOURCES += fs/ramfs.c  # 添加 ramfs 文件系统
C_SOURCES += fs/vfs.c  # 添加 VFS 层
C_SOURCES += fs/fat32.c # 添加 FAT32 文件系统驱动
C_SOURCES += net/core.c net/socket.c  # 网络核心和 UDP socket
C_SOURCES += net/tcp.c  # stateful TCP transport with retransmission
C_SOURCES += net/loopback.c  # 添加回环设备
C_SOURCES += net/rtl8139.c  # 添加 RTL8139 网卡驱动
C_SOURCES += net/e1000.c  # 添加 E1000 网卡驱动
C_SOURCES += net/wifi/wifi.c  # 添加 WiFi 主模块
C_SOURCES += net/wifi/reg.c  # 添加寄存器操作
C_SOURCES += net/wifi/hw.c  # 添加硬件初始化
C_SOURCES += net/wifi/intel.c  # 添加 Intel WiFi 硬件初始化
C_SOURCES += net/wifi/intel_dma.c  # 添加 Intel DMA 实现
C_SOURCES += net/wifi/intel_fw.c  # 添加 Intel 固件通信
C_SOURCES += net/wifi/intel_fw_parser.c  # 添加 Intel 固件解析器
C_SOURCES += net/wifi/dma.c  # 添加 DMA 管理
C_SOURCES += net/wifi/firmware.c  # 添加固件加载
C_SOURCES += net/rtl8188eu_wifi/rtl8188eu_usb.c  # RTL8188EUS USB WiFi
C_SOURCES += net/rtl8188eu_wifi/wpa2_crypto.c # WPA2-PSK crypto primitives
C_SOURCES += net/aic8800dc_wifi/aic8800dc_wpa2.c
C_SOURCES += net/rtl8188eu_wifi/rtl8188eufw.c  # RTL8188EUS firmware
C_SOURCES += net/rtl8188eu_wifi/rtl8188eu_tables.c # RTL8188E PHY/AGC/RF tables
C_SOURCES += net/aic8800dc_wifi/aic8800dc_usb.c # AIC8800DC USB WiFi bring-up stub
C_SOURCES += net/aic8800dc_wifi/aic8800dc_firmware.c # AIC8800DC embedded firmware loader
C_SOURCES += net/aic8800dc_wifi/aic8800dc_boot.c # AIC8800DC firmware boot sequence
C_SOURCES += net/aic8800dc_wifi/aic8800dc_ipc.c # AIC8800DC post-boot handshake (MM task)
C_SOURCES += net/aic8800dc_wifi/aic8800dc_scan.c # AIC8800DC full-MAC Wi-Fi scan (SCANU task)
C_SOURCES += net/aic8800dc_wifi/aic8800dc_boot_tables.c # generated from upstream compat tables
C_SOURCES += net/aic8800dc_wifi/embedded/aic8800dc_fw_userconfig.c
C_SOURCES += net/aic8800dc_wifi/embedded/aic8800dc_fw_patch.c
C_SOURCES += net/aic8800dc_wifi/embedded/aic8800dc_fw_patch_u02.c
C_SOURCES += net/aic8800dc_wifi/embedded/aic8800dc_fw_tbl_u02.c
C_SOURCES += net/aic8800dc_wifi/embedded/aic8800dc_fw_patch_ipc.c
C_SOURCES += net/aic8800dc_wifi/embedded/aic8800dc_fw_patch_ipc_u02.c
C_SOURCES += net/aic8800dc_wifi/embedded/aic8800dc_fw_tbl_ipc_u02.c
C_SOURCES += net/aic8800dc_wifi/embedded/aic8800dc_fw_lmac.c
C_SOURCES += net/wifi/ieee80211.c  # 添加 802.11 帧处理
# Intel WiFi 固件（小型占位固件，真实固件由用户态加载）
C_SOURCES += net/wifi/firmware/intel/iwlwifi-6000g2a.c
# 真实固件文件放在用户空间，不在内核编译时包含
# Atheros WiFi 固件
C_SOURCES += net/wifi/firmware/atheros/ath10k_qca9377.c
# C_SOURCES += net/wifi/firmware/atheros/fw-5.c  # 暂时禁用大容量固件 (783KB)
# C_SOURCES += mm/slab.c  # 暂时禁用 Slab 分配器
# vbe_thunk.s 暂时禁用 - 实模式切换太复杂
ASM_SOURCES = boot.s vectors.s task_impl.s interrupt_exit.s trap_entry.s # vbe_thunk.s #copy_user_32.s

# 目标文件
C_OBJECTS = $(C_SOURCES:.c=.o)
ASM_OBJECTS = $(ASM_SOURCES:.s=.o)
OBJECTS = $(ASM_OBJECTS) $(C_OBJECTS)

# 最终目标
TARGET = kernel.bin
RAW_TARGET = kernel.raw

# Offset 计算工具
OFFSETcalc = calc_task_offset
OFFSET_GEN = gen_asm_offsets
OFFSET_HEADER = task_offsets.s

# 默认目标（依赖自动生成的偏移量文件）
all: $(OFFSET_HEADER) $(TARGET) $(RAW_TARGET) desktop longrun ai

opengl-test:
	+$(MAKE) -C opengl gl_test.elf

minecraft-test:
	+$(MAKE) -C Minecraft mc.elf

graph-objects: graph/src/graph.o graph/src/context.o graph/src/window.o graph/src/system.o graph/src/selftest.o graph/backends/framebuffer_backend.o

# 自动生成汇编偏移量文件（推荐方式）
$(OFFSET_HEADER): gen_asm_offsets.c include/task.h
	@echo "Generating assembly offset constants..."
	$(CC) $(TARGET_ARCH) -o $(OFFSET_GEN) gen_asm_offsets.c $(INCLUDES)
	./$(OFFSET_GEN) > $(OFFSET_HEADER)
	@echo "Generated: $(OFFSET_HEADER)"
	@echo ""

# 计算 task_t 结构体偏移量（旧方式，保留用于调试）
calc-offset: calc_task_offset.c
	@echo "Compiling offset calculator..."
	$(CC) $(TARGET_ARCH) -o $(OFFSETcalc) calc_task_offset.c $(INCLUDES)
	@echo ""
	./$(OFFSETcalc)
	@echo ""
	@echo "====================="
	@echo "Copy the TASK_IFRAME value above to task_impl.s line 18:"
	@echo "  .set TASK_IFRAME, <value>"
	@echo "====================="
	@echo ""
	@echo "⚠️  更好的方式是使用自动生成的偏移量文件！"
	@echo "   make gen-offsets  会生成 task_offsets.s"
	@echo "   然后在 task_impl.s 中包含该文件即可"
	@echo "====================="

# 生成偏移量文件（快捷命令）
gen-offsets: $(OFFSET_HEADER)
	@echo "✓ Offset file generated successfully!"

# 使用gcc链接（推荐）
desktop:
	+$(MAKE) -C hillsonOs_desktop

# Optional LVGL user-space test application; excluded from the default build.
lvglanet:
	+$(MAKE) -C test lvglanet.elf

# Build the native Hillson OS AI Assistant user-space ELF.
ai:
	+$(MAKE) -C ai all

ai-agent:
	+$(MAKE) -C ai/agent agent.elf

# Build the post-boot GGUF USB I/O probe. The model stays on the USB volume.
longrun:
	+$(MAKE) -C test/longrun longrun.elf

$(TARGET): $(OBJECTS) linker/os.ld
	$(LD) $(LDFLAGS) -o $@ $(OBJECTS)
	@echo "Linked: $@"

# 生成原始二进制文件
$(RAW_TARGET): $(TARGET)
	$(OBJCOPY) -O binary $(TARGET) $(RAW_TARGET)
	@echo "Generated raw binary: $@"

# 明确排除大容量固件文件不被编译到内核
net/wifi/firmware/intel/iwlwifi-6000g2a-6-real.o:
	@echo "SKIPPED: $< (large firmware, userspace only)"

net/wifi/firmware/atheros/fw-5.o:
	@echo "SKIPPED: $< (large firmware, disabled)"

# 编译C文件
%.o: %.c
	$(CC) $(CFLAGS) $(INCLUDES) -c $< -o $@
	@echo "Compiled: $<"

# 编译汇编文件
%.o: %.s
	$(AS) $(ASFLAGS) -c $< -o $@
	@echo "Assembled: $<"

# task_impl.s includes generated structure offsets.  Make this an explicit
# prerequisite so clean parallel builds generate the file before assembling it.
task_impl.o: $(OFFSET_HEADER)

clean:
	+$(MAKE) -C hillsonOs_desktop clean
	+$(MAKE) -C opengl clean
	+$(MAKE) -C Minecraft clean
	+$(MAKE) -C test clean
	+$(MAKE) -C ai/agent clean
	rm -f $(OBJECTS) $(TARGET) $(RAW_TARGET) *.o *~ *.map *.iso $(OFFSETcalc) $(OFFSET_GEN) $(OFFSET_HEADER)
	@echo "Cleaned object files and binaries"

.PHONY: all desktop lvglanet longrun ai ai-agent graph-objects opengl-test clean help

help:
	@echo "可用目标:"
	@echo "  all         - 编译所有目标 (默认，自动生成偏移量文件)"
	@echo "  kernel.bin  - 编译ELF内核文件"
	@echo "  kernel.raw  - 生成原始二进制文件"
	@echo "  gen-offsets - 生成 task_offsets.s (汇编偏移量常量)"
	@echo "  ai           - 构建 AI agent ELF"
	@echo "  calc-offset - 计算 task_t 结构体偏移量 (调试用)"
	@echo "  clean       - 清理对象文件"
	@echo "  help        - 显示此帮助信息"

.PHONY: all clean help calc-offset gen-offsets desktop


