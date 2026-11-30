# AI subsystem entry point. Individual implementations live in their modules.
.PHONY: all inference agent probe clean

all: inference

inference:
	+$(MAKE) -C inference ai.elf

agent:
	+$(MAKE) -C agent agent.elf

probe:
	+$(MAKE) -C probe gguf_probe.elf

clean:
	+$(MAKE) -C inference clean
	+$(MAKE) -C agent clean
	+$(MAKE) -C probe clean
