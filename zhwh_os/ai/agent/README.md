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
