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

It runs the user-space verifier/interpreter self-test. Kernel event transport
can be connected to this directory when the scheduler and syscall hooks are
enabled.
