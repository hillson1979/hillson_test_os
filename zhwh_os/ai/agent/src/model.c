#include "agent.h"
#include "../../inference/include/transformer.h"

extern int ai_inference_main(int argc, char **argv);

int ai_model_start(void)
{
    char *argv[] = { "ai", 0 };
    printf("[AI] starting local Granite inference; use /exit to return\n");
    return ai_inference_main(1, argv);
}
