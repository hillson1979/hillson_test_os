# Intel GPU backend roadmap

The first milestone is a read-only PCI probe for Intel HD Graphics 620
(Kaby Lake GT2, commonly PCI ID `8086:5916`). It reports the PCI command
register and BAR layout but deliberately does not write Intel display or GPU
registers.

The display backend will be implemented in stages:

1. PCI identification and BAR/MMIO discovery.
2. MMIO mapping with cache policy and reset-safe register access.
3. Display-only framebuffer modeset.
4. GEM/GTT-style buffer management.
5. Ring/engine submission and fences.
6. A GPU backend connected to `gpu_device` and OpenGL.

The current probe is not a replacement for Linux `i915`; it is an independent
zhwh_os driver and intentionally starts with a safe discovery step.
