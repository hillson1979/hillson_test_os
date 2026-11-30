# AI subsystem layout

- `inference/`: standalone Granite user-space inference engine and its GGUF/MatMul code.
- `agent/`: assistant services, split into `src/`, `include/`, `docs/`, and generated `build/` objects.
- `probe/`: post-boot USB GGUF I/O probe; implementation is in `src/`.
- `tools/`: host-side model download and read-only GGUF inspection scripts.
- `models/`: local model files. Large model assets are ignored by Git and are not embedded in the kernel or ISO.

Build targets from `zhwh_os/`:

```sh
make ai-inference
make ai-agent
make ai-probe
```

The top-level `ai/Makefile` is the module entry point. Running `make -C ai` builds the inference target.
