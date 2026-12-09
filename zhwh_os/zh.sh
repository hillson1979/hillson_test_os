#!/bin/bash
cd "$(dirname "$0")" || exit 1
[ -d iso/boot/grub ] || mkdir -p iso/boot/grub
cp kernel.bin iso/boot/

# AI engine
[ -f ai/inference/ai.elf ] && cp ai/inference/ai.elf iso/boot/

# Post-boot USB GGUF probe (the model itself remains on the USB volume).
[ -f ai/probe/gguf_probe.elf ] && cp ai/probe/gguf_probe.elf iso/boot/

# 只复制存在的 .elf 文件

[ -f test/lvglanet.elf ] && cp test/lvglanet.elf iso/boot/
[ -f test/longrun/longrun.elf ] && cp test/longrun/longrun.elf iso/boot/

[ -f hillsonOs_desktop/desktop.elf ] && cp hillsonOs_desktop/desktop.elf iso/boot/
[ -f java/jvm.elf ] && cp java/jvm.elf iso/boot/
if [ -f java/test/HelloWorld.class ]; then
    mkdir -p iso/java/classes
    cp java/test/HelloWorld.class iso/java/classes/
fi
[ -f opengl/gl_test.elf ] && cp opengl/gl_test.elf iso/boot/
[ -f Minecraft/mc.elf ] && cp Minecraft/mc.elf iso/boot/

cat > iso/boot/grub/grub.cfg << 'EOF'
set timeout=5
set default=0

insmod vbe
insmod multiboot2
set gfxmode=1024x768x32
terminal_output gfxterm

menuentry "HillsonOS Desktop" {
    multiboot2 /boot/kernel.bin
    module2 /boot/desktop.elf
    module2 /boot/jvm.elf jvm.elf
    module2 /java/classes/HelloWorld.class java/classes/HelloWorld.class
    boot
}

menuentry "HillsonOS 72-hour network stability test" {
    multiboot2 /boot/kernel.bin
    module2 /boot/desktop.elf
    module2 /boot/longrun.elf longrun.elf
    boot
}

menuentry "OpenGL Graph Test" {
    multiboot2 /boot/kernel.bin
    module2 /boot/gl_test.elf
    boot
}

menuentry "Minecraft Test" {
    multiboot2 /boot/kernel.bin
    module2 /boot/mc.elf
    boot
}


menuentry "My OS - LVGL + Network Test (Video Player)" {
    multiboot2 /boot/kernel.bin
    module2 /boot/lvglanet.elf
    boot
}


EOF
grub-mkrescue -o os.iso iso
echo "ISO created: os.iso"

echo ""
echo "============================================"
echo "To run with QEMU, use:"
echo "  qemu-system-i386 -cdrom os.iso -vga std -display sdl"
echo ""
echo "With USB mouse support:"
echo "  qemu-system-i386 -cdrom os.iso -vga std -display sdl -device piix3-usb-uhci,id=usb -device usb-tablet,bus=usb.0"
echo ""
echo "With serial output:"
echo "  qemu-system-i386 -cdrom os.iso -vga std -display sdl -serial file:./output.txt"
echo "============================================"
echo ""
