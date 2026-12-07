# Hillson kernel eBPF module

This directory contains the kernel side of the eBPF-Lite split. The current
kernel ABI only exposes bounded event publication; bytecode verification and
execution remain in `ai/agent` as the user module. The module deliberately
does not provide arbitrary kernel memory access, helpers, maps, JIT, or
backward loops.

The user Agent command is:

```text
ai agent ebpf
```

It runs the user-space verifier/interpreter self-test on synthetic events,
then drains actual bounded syscall-entry samples collected by the kernel
module. The synthetic self-test is test data; the separately listed kernel
events are real syscall entries. The kernel still does not verify or execute
uploaded eBPF bytecode.
