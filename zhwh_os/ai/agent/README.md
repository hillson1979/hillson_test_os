# Hillson OS AI Assistant — Agent v0.1

[English](README.md) | [简体中文](README.zh-CN.md)

This directory adds a small native i386 user-space assistant on top of the
existing `zhwh_os/ai` inference-engine work. It does not replace
`../infer.c`, `../transformer.c`, or the GGUF/MatMul code.

## Current v0.1 scope

- Native user ELF with a small command loop.
- Reads memory statistics through the existing `SYS_GET_MEM_STATS` syscall.
- Runs read-only offline memory diagnostics.
- Stores and displays user notes in `/ai_memory.log`.
- Reports the model-adapter state honestly; it does not pretend that an LLM
  conversation or Ollama connection is already implemented.
- Does not execute generated code, invoke a shell, or modify hardware.

## Build

From this directory:

```sh
make
```

The Makefile uses the same 32-bit freestanding toolchain, user linker script,
and compatibility objects used by the existing AI target. It places
`agent.elf` in `../../iso/boot/`.

If your environment does not have 32-bit GCC multilib support, install the
appropriate i386 compiler/runtime support or use the same toolchain already
used to build `zhwh_os/ai/ai.elf`.

## Run

Boot the ISO containing `/boot/agent.elf` and launch it through the existing
user ELF loader / shell mechanism. This first commit intentionally does not
change the kernel boot path or automatically launch the Agent.

## Important integration notes

1. `SYS_GET_MEM_STATS` currently returns three 32-bit page counters through
   a user pointer. The Agent mirrors that ABI locally.
2. The user library currently exposes UDP helpers but no TCP stream socket or
   HTTP client API. Ollama's HTTP API therefore cannot be connected safely
   from this target yet. Add a TCP socket/syscall layer before implementing
   the Ollama adapter.
3. The memory log uses the existing VFS open/read/write calls. Persistence
   across reboot depends on the path being backed by a persistent filesystem;
   if it resolves to RAMFS, the log is volatile.
4. Existing syscall pointer validation and file-descriptor semantics should
   be hardened separately before treating generated code or model output as
   trusted input.

## Next milestones

- Add a stable user syscall wrapper for memory stats (avoid inline ABI code).
- Add VFS directory creation and a persistent mount selection for memory.
- Add bounded TCP sockets and an HTTP/JSON client for Ollama.
- Connect the existing tokenizer/model runner to an Agent model interface.
- Add explicit user confirmation and process isolation before any code execution.


## v0.3: Formatting and USB toolchain configuration

The Agent directory uses a consistent C style: four-space indentation,
K&R braces, explicit control flow, and multi-line public interfaces.
The orchestrator exposes named error codes and uses round-robin task
selection so an early task does not permanently starve later tasks.

### USB-hosted toolchain

A development host can use a cross toolchain stored on a mounted USB volume:

```sh
make TOOLCHAIN_ROOT=/mnt/usb/toolchains/i686-elf
```

Or specify compiler and linker paths directly:

```sh
make CC=/mnt/usb/toolchains/bin/i686-elf-gcc \\
     LD=/mnt/usb/toolchains/bin/i686-elf-ld
```

The current Makefile links through the GCC driver to preserve compiler runtime
and linker options. This is a host-side USB toolchain configuration, not yet
native execution inside Hillson OS. Native execution requires a matching
executable ABI, C runtime, process and filesystem interfaces, and a target
GCC/Binutils port.


## v0.4: USB toolchain probe (phase one)

The Agent now includes `toolchain.c/.h` and exposes two commands:

```text
toolchain         Inspect the USB toolchain directory
build <source>    Check whether the native build path can run
```

Expected package layout:

```text
/usb/toolchains/i686-elf/
|-- TOOLCHAIN.MF
`-- bin/
    |-- i686-elf-gcc
    `-- i686-elf-ld
```

Example manifest:

```ini
format=ELF32
machine=i386
host_abi=hillson-i386-user-v1
target=i686-elf
gcc=i686-elf-gcc
ld=i686-elf-ld
```

The probe uses the existing `lsdisk()` interface to trigger/check the USB
mount, lists the tool directory, reads the GCC/LD ELF headers, and checks the
declared native host ABI. ELF machine `EM_386` describes the CPU architecture
of the executable; it does not prove that the binary uses the Hillson OS
syscall ABI or can run on the current system.

**GCC/LD are not launched in this phase.** The existing `spawn()` path is a
special-purpose ELF launcher, not a general process API. The user runtime
also lacks the complete process wait, pipe, environment, and compiler runtime
support required by GCC/Binutils. Storing a toolchain on USB does not by itself
make a Linux-hosted compiler executable inside Hillson OS.

Implemented: USB mount probe, directory listing, GCC/LD presence checks,
ELF32/i386 header checks, native host ABI manifest check, and command entry
points. Not implemented: invoking GCC/LD, linking, returning compiler logs,
or automatic repair/retry.

The next prerequisite is a general user-process interface (address-space
isolation, argv/env, exit status, wait, file descriptors, and pipes), followed
by a Hillson-target cross toolchain and matching runtime libraries.


## v0.5: Self-test and performance observability (phase one)

This phase adds three modules:

- `selftest.c/.h`: validates round-robin alternation between two Agent tasks,
  each containing eight steps, and checks their final task states.
- `benchmark.c/.h`: measures approximate user-space `yield()` call throughput
  over three samples.
- `interrupt_test.c/.h`: reports missing interrupt telemetry without invoking
  hardware tests or changing interrupt-controller/device state.

New commands:

```text
selftest       Test Agent orchestrator round-robin fairness
benchmark      Measure coarse yield-call throughput
interrupts     Show available and missing interrupt telemetry
```

### Interpreting the results

`selftest` tests only the Agent orchestrator. It is not a kernel process
scheduler benchmark. The current orchestrator is a global singleton without
snapshot/restore support, so the test runs only when no Agent is registered
and no task has been submitted. It refuses to reset a non-empty scheduler.

`benchmark` uses the existing `time_seconds()` RTC interface, which has
one-second granularity. Its result is an approximate count of user-space
`yield()` calls per second; it is not context-switch latency, CPU cycles, or
scheduler latency. This clock cannot measure microsecond-scale events.

`interrupts` is a passive capability report. Although the user library
declares MSI and E1000 interrupt test entry points, this command does not call
them. Generic IRQ counters, vector statistics, ISR entry/exit timestamps,
maximum ISR duration, and interrupt-latency telemetry are not currently
available to this Agent.

### Next step: read-only kernel telemetry

Meaningful kernel process and interrupt measurements require read-only
telemetry from the kernel, including:

- Per-task run/switch counts, ready-queue wait time, and execution time.
- Per-IRQ/vector event counts and error/loss counters.
- IRQ entry/exit timestamps, maxima, and latency histograms.
- Clock-interrupt jitter, long interrupt-disabled intervals, and interrupt
  storm counters.

Those interfaces are not implemented in this phase. This phase modifies only
`zhwh_os/ai/agent/`; it does not fabricate kernel metrics or automatically
patch scheduler/ISR code.


## v0.6: Hillson eBPF-Lite VM prototype

This phase adds `ebpf.c/.h`, a small pointer-free bytecode interpreter that
runs in Agent user space. It is an eBPF-inspired restricted instruction set,
not Linux eBPF compatibility and not a kernel-attached runtime.

Supported instructions: immediate move, add, bitwise AND, equality/inequality
and greater-than conditional branches, forward unconditional branches, and
exit. Programs are limited to 64 instructions and six 64-bit virtual
registers. The verifier rejects unknown opcodes, invalid registers, backward
branches, out-of-range targets, and programs without a final exit instruction.
The interpreter also enforces an instruction execution budget.

The event ABI defines scheduler switch, IRQ enter/exit, and syscall
enter/exit records. The initial self-test feeds synthetic events to a
filter program and verifies accept/drop behavior.

Command:

```text
ebpf    Show VM capability and run the synthetic-event self-test
```

**Important boundary:** the VM currently executes inside the user-space Agent.
It does not attach to interrupt handlers, scheduler paths, or syscall entry
points. No kernel events are read. Kernel probe registration, a protected
loader, maps, ring buffer, helper ABI, and kernel-to-user event transport are
future work. JIT compilation is intentionally deferred; the first target is
a small auditable interpreter.
