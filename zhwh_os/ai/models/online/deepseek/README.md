# DeepSeek remote model

`deepseek_api.c` is the C-side adapter used by HillsonOS. It sends the same
`HAI1` UDP framing as the existing agent protocol. The DeepSeek API key and
HTTPS request are kept off the OS and handled by the Windows client.

The bridge listens on UDP port `7778` by default and forwards requests to
DeepSeek's OpenAI-compatible endpoint.
