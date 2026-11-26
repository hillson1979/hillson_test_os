#ifndef _AICWF_USERCONFIG_H_
#define _AICWF_USERCONFIG_H_

/**
 * userconfig_parsing - shared "cmd=value" text config parser
 *
 * Parses a userconfig text buffer line by line. Lines starting with '#'
 * are passed through the PRINT path (logged by the implementation),
 * "command=value" lines are dispatched to the @set_value callback.
 *
 * @buffer: text to parse (not necessarily NUL terminated)
 * @size:   number of bytes in @buffer
 * @set_value: callback invoked for each parsed "command=value" pair
 */
void userconfig_parsing(char *buffer, int size,
                        void (*set_value)(char *command, char *value));

#endif /* _AICWF_USERCONFIG_H_ */
