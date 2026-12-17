# AI subsystem layout

- `agent/`: assistant services, split into `src/`, `include/`, `docs/`, and generated `build/` objects.
- `models/local/granite/`: Granite model and its Windows bridge helpers.
- `models/online/deepseek/`: DeepSeek C protocol adapter and Windows API client.

Build targets from `zhwh_os/`:

```sh
make ai-agent
```

The top-level `ai/Makefile` is the module entry point. Running `make -C ai` builds the inference target.
