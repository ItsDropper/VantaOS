/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#ifndef VANTA_SHELL_PATH_H
#define VANTA_SHELL_PATH_H

/*
 * Parse one or two shell path arguments in place. Unquoted whitespace separates
 * arguments; single and double quotes preserve whitespace, and backslash
 * escapes the following byte. The parser never allocates and rejects malformed
 * quoting, dangling escapes, empty arguments, and unexpected extra arguments.
 */
static inline int vanta_shell_path_space(char value)
{
    return value == ' ' || value == '\t';
}

static inline int vanta_shell_parse_path_token(char **cursor, char **token)
{
    if (!cursor || !*cursor || !token)
        return 0;

    char *read = *cursor;
    while (vanta_shell_path_space(*read))
        read++;
    if (*read == '\0')
        return 0;

    char *write = read;
    *token = write;
    char quote = (*read == '\'' || *read == '"') ? *read++ : '\0';
    int closed = quote == '\0';

    while (*read)
    {
        if (quote && *read == quote)
        {
            read++;
            closed = 1;
            break;
        }
        if (!quote && vanta_shell_path_space(*read))
            break;
        if (*read == '\\')
        {
            read++;
            if (!*read)
                return 0;
        }
        *write++ = *read++;
    }

    if (!closed || write == *token)
        return 0;
    if (quote && *read && !vanta_shell_path_space(*read))
        return 0;

    char *next = read;
    while (vanta_shell_path_space(*next))
        next++;
    *write = '\0';
    *cursor = next;
    return 1;
}

static inline int vanta_shell_parse_path_argument(char *arguments,
                                                   char **path_out)
{
    if (!arguments || !path_out)
        return 0;
    char *cursor = arguments;
    if (!vanta_shell_parse_path_token(&cursor, path_out))
        return 0;
    return *cursor == '\0';
}

static inline int vanta_shell_parse_two_path_arguments(char *arguments,
                                                        char **source_out,
                                                        char **destination_out)
{
    if (!arguments || !source_out || !destination_out)
        return 0;
    char *cursor = arguments;
    if (!vanta_shell_parse_path_token(&cursor, source_out) ||
        !vanta_shell_parse_path_token(&cursor, destination_out))
        return 0;
    return *cursor == '\0';
}

#endif
