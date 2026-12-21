#ifndef HILLSON_CHINESE_UTF8_H
#define HILLSON_CHINESE_UTF8_H

#include "stdint_compat.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Decode one strict UTF-8 sequence.  Invalid input consumes one byte and
 * returns U+FFFD, so callers can always make forward progress. */
int chinese_utf8_decode(const char *text, int available, uint32_t *codepoint);
int chinese_utf8_encode(uint32_t codepoint, char out[4]);

/* All offsets are byte offsets.  These helpers keep edit cursors on UTF-8
 * character boundaries. */
int chinese_utf8_next_offset(const char *text, int length, int offset);
int chinese_utf8_prev_offset(const char *text, int length, int offset);
int chinese_utf8_count(const char *text, int length);
int chinese_utf8_prefix(const char *text, int length, int byte_limit);

#ifdef __cplusplus
}
#endif

#endif
