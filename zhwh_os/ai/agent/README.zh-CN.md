# Hillson OS AI Assistant — Agent v0.2（中文版）

[English](README.md) | **简体中文**

本目录在现有 `zhwh_os/ai` 推理引擎的基础上，增加了一个轻量级、原生运行于 i386 用户空间的 AI 助手程序。

本模块不会替换现有的 `../infer.c`、`../transformer.c`，也不会替换 GGUF / MatMul 推理代码，而是在其上提供 Agent 层的基础结构。

## v0.1 当前功能范围

- 提供原生用户态 ELF 程序和简单的命令行交互循环。
- 通过现有的 `SYS_GET_MEM_STATS` 系统调用读取内存统计信息。
- 执行只读的离线内存诊断。
- 将用户备注保存到 `/ai_memory.log`，并支持读取和显示。
- 如实报告模型适配器的连接状态；当前版本不会假装已经具备 LLM 对话能力，也不会声称已经连接 Ollama。
- 不执行模型生成的代码、不调用 Shell，也不主动修改硬件状态。

## 编译

在本目录下执行：

```sh
make
```

Makefile 使用与现有 AI 目标相同的 32 位 freestanding 工具链、用户程序链接脚本和兼容性对象文件。

编译完成后，生成的 `agent.elf` 会被复制到：

```text
../../iso/boot/agent.elf
```

如果当前环境缺少 GCC 的 32 位 multilib 支持，请安装相应的 i386 编译工具链和运行库，或者使用已经能够编译 `zhwh_os/ai/ai.elf` 的同一套工具链。

## 运行

启动包含 `/boot/agent.elf` 的 ISO，然后通过 Hillson OS 现有的用户态 ELF 加载器或 Shell 启动该程序。

v0.1 不修改内核启动流程，也不会在系统启动时自动运行 Agent。

## 重要集成说明

1. **内存统计接口**

   当前 `SYS_GET_MEM_STATS` 系统调用通过用户态指针返回三个 32 位页计数值：总页数、空闲页数和已使用页数。Agent 在本地定义了与该接口对应的数据结构。

2. **Ollama 网络接口**

   当前用户态库提供 UDP 网络辅助接口，但尚未提供 TCP 流式 Socket 或 HTTP 客户端 API。因此，当前版本还不能直接、安全地调用 Ollama 的 HTTP API。

   在实现 Ollama 适配器之前，需要先增加 TCP Socket / 系统调用支持，再实现 HTTP 和 JSON 请求处理。

3. **记忆文件与持久化**

   记忆文件通过现有 VFS 的文件打开、读取和写入接口访问。

   是否能够跨重启保存，取决于该路径最终由哪个文件系统提供。如果文件位于 RAMFS 中，重启后内容会丢失；如果以后挂载到持久化存储，则可以实现长期保存。

4. **系统调用安全**

   在将模型输出视为可信输入之前，还需要进一步加强系统调用的用户指针校验和文件描述符语义。

   当前版本不会执行模型生成的代码。未来增加工具执行能力时，应采用明确的用户授权、权限限制和进程隔离机制。

## 下一阶段计划

- 为内存统计接口增加稳定的用户态库封装，避免 Agent 直接内联系统调用 ABI。
- 增加 VFS 目录创建能力，并支持为 AI 记忆选择持久化挂载点。
- 增加有界 TCP Socket 接口，以及面向 Ollama 的 HTTP / JSON 客户端。
- 将现有 Tokenizer 和模型推理引擎接入统一的 Agent 模型接口。
- 在执行任何生成代码或系统操作前，加入明确的用户确认和进程隔离机制。


## v0.2：Agent 编排引擎

新增 `orchestrator.h/.c`，提供固定容量、协作式任务调度：

- 最多注册 8 个 Agent，每个 Agent 由名称、描述和 C 回调组成。
- 最多保存 8 个任务，每个任务最多 8 个步骤。
- 支持顺序工作流；每次 `ai_orch_tick()` 最多执行一个步骤。
- 支持排队、运行、成功、失败、取消等任务状态及进度查询。
- 不使用堆分配、不创建线程、不增加内核系统调用。
- 由桌面主循环或调用方主动推进调度。

桌面 AI Assistant 已增加以下命令：

```text
agents       列出已注册 Agent
plan check   创建系统健康检查工作流
tick         推进一个工作流步骤
tasks        查看最近工作流状态
```

当前内置两个示例 Agent：`system_status` 和 `memory_check`。这证明了桌面层到调度器的原生调用链，但尚未接入 LLM 自动规划，也不执行 Shell 或模型生成代码。

### 编排 API

- `ai_orch_init()`：初始化调度器。
- `ai_orch_register_agent()`：注册 Agent 回调。
- `ai_orch_submit_plan()`：提交有界步骤计划。
- `ai_orch_tick()`：执行一个步骤。
- `ai_orch_get_task()` / `ai_orch_get_agent()`：查询状态。
- `ai_orch_cancel()`：取消尚未完成的任务。

Agent 回调返回 0 表示成功，非 0 表示失败。回调必须有界执行，不应阻塞等待用户输入。

### 当前限制

这是确定性的任务编排层，不是 LLM 规划器；计划由调用方显式提供。任务执行采用单线程协作式调度，不能抢占正在运行的回调。任务状态保存在内存中，重启后不会保留。后续再接入模型规划、工具权限策略、超时和持久化任务记录。


## v0.3：代码规范与 USB 工具链配置

本目录采用统一 C 风格：4 空格缩进、K&R 花括号、显式控制流、
公共接口逐项换行，并为编排器定义统一错误码。修改范围仅限本目录。

### USB 工具链

Agent Makefile 支持从开发 USB 挂载目录选择交叉工具链：

```sh
make TOOLCHAIN_ROOT=/mnt/usb/toolchains/i686-elf
```

默认查找 `$(TOOLCHAIN_ROOT)/bin/` 下的工具。也可以直接指定：

```sh
make CC=/mnt/usb/toolchains/bin/i686-elf-gcc \\
     LD=/mnt/usb/toolchains/bin/i686-elf-ld
```

实际链接仍由 GCC 驱动执行，以确保 `libgcc` 和链接参数保持一致；
`LD` 变量用于工具链检查及后续直接链接器工作流。

**重要：** 该方式表示构建主机从已挂载的 USB 目录调用工具链。
当前 Hillson OS 尚不能直接执行 Linux 版 GCC/LD。要在 OS 内运行，
还需原生可执行格式、C 库/系统调用兼容层、进程与文件接口，以及
目标架构匹配的 GCC/Binutils 构建。不能把 Linux 交叉编译器直接复制到
USB 后就认为已经可以在 Hillson OS 内运行。

### 当前编排器调度行为

调度器使用轮转游标选择任务，每次 tick 最多运行一个 Agent 回调，
避免早期任务长期占据第一个槽位。Agent 回调必须短小且有界；
取消操作不能抢占正在执行的同步回调。


## v0.4：USB 工具链探测器（第一阶段）

新增 `toolchain.c/.h`，并将其加入 Agent Makefile。Agent 命令行增加：

```text
toolchain         检查 USB 工具链目录
build <source>    检查并尝试进入构建流程（当前安全门禁会拒绝执行）
```

默认目录约定：

```text
/usb/toolchains/i686-elf/
├── TOOLCHAIN.MF
└── bin/
    ├── i686-elf-gcc
    └── i686-elf-ld
```

清单示例：

```ini
format=ELF32
machine=i386
host_abi=hillson-i386-user-v1
target=i686-elf
gcc=i686-elf-gcc
ld=i686-elf-ld
```

探测器通过现有 `lsdisk()` 触发 `/usb` 挂载检查，再列出工具目录、
读取 GCC/LD 的 ELF 头并检查清单中的本机执行 ABI 标记。ELF 头中的
`EM_386` 只说明可执行文件的 CPU 架构，不代表它使用 Hillson OS
系统调用 ABI，也不代表当前系统可以运行它。

**当前阶段不会启动 GCC/LD。** 现有 `spawn()` 是特殊用途的 ELF 启动
路径，不是完整的通用进程管理接口；用户态也缺少完整的进程等待、
管道、环境变量和编译器运行库支持。即使工具文件位于 USB，也不能
据此认为编译器已经能在 Hillson OS 内执行。

### 当前实现边界

- 已实现：USB 挂载触发、目录扫描、GCC/LD 文件存在检查、ELF32/i386
  文件头检查、本机执行 ABI 清单检查。
- 已实现：`toolchain` 和 `build <source>` 命令入口。
- 暂未实现：执行 GCC、执行 LD、链接目标 ELF、编译错误回传和自动重试。
- 不会：将不兼容的 Linux 主机程序交给现有 `spawn()` 强行运行。

下一步应先实现通用用户进程接口（独立地址空间、argv/env、退出码、
wait、文件描述符与管道），再为 GCC/Binutils 建立 Hillson 目标交叉工具链
及对应运行库。完成这些工作后，才能逐步实现 OS 内自举编译。


## v0.5：自测试与性能观测（第一阶段）

新增以下模块：

- `selftest.c/.h`：用两个 Agent 任务、每个 8 个步骤，验证 Agent 编排器是否按 A/B 交替执行，并检查两个任务最终状态。
- `benchmark.c/.h`：测量用户态循环调用 `yield()` 的粗略吞吐量，连续采样 3 次。
- `interrupt_test.c/.h`：报告当前用户态缺失的中断观测数据，不触发硬件测试，不修改中断控制器或设备状态。

新增命令：

```text
selftest       测试 Agent 编排器轮转公平性
benchmark      粗略测量 yield 调用吞吐量
interrupts     显示当前中断观测能力与缺失项
```

### 如何理解测试结果

`selftest` 只验证 Agent 编排器自身的任务轮转，不是内核进程调度器测试。当前编排器是全局单例，没有任务快照/恢复接口，因此自测试只允许在没有注册 Agent、没有提交任务的空调度器上运行；如果调度器非空，会拒绝执行，避免清空现有工作流。

`benchmark` 使用现有 `time_seconds()` RTC 秒级时间接口。结果是每秒执行的 `yield()` 调用次数近似值，不是上下文切换延迟、CPU 周期数或调度延迟。RTC 精度不足以测量微秒级事件。

`interrupts` 是只读能力报告。用户库虽然声明了 MSI 和 E1000 中断测试入口，但本命令不会调用它们。当前没有通用 IRQ 计数、向量统计、ISR 进入/退出时间戳、最大 ISR 执行时间或中断延迟接口。

### 下一步：内核只读观测接口

要真正评估内核进程和中断能力，后续需要由内核提供只读遥测接口，例如：

- 每个任务的运行次数、切换次数、就绪等待时间和运行时间；
- 每个 IRQ/vector 的触发计数、丢失/异常计数；
- IRQ 入口时间戳、ISR 完成时间戳、最大值与直方图；
- 时钟中断抖动、长时间关中断区间和中断风暴计数。

这些接口尚未在本阶段实现。本阶段严格只修改 `zhwh_os/ai/agent/`，不会伪造内核性能数据，也不会自动修改 ISR 或调度器。
