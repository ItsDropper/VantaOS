/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#include <vanta/shell_path.h>

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void expect_one(const char *input, const char *expected)
{
    char buffer[256];
    char *path = 0;
    size_t length = strlen(input);
    assert(length < sizeof(buffer));
    memcpy(buffer, input, length + 1U);
    assert(vanta_shell_parse_path_argument(buffer, &path));
    assert(strcmp(path, expected) == 0);
}

static void reject_one(const char *input)
{
    char buffer[256];
    char *path = 0;
    size_t length = strlen(input);
    assert(length < sizeof(buffer));
    memcpy(buffer, input, length + 1U);
    assert(!vanta_shell_parse_path_argument(buffer, &path));
}

static void expect_two(const char *input, const char *source_expected,
                       const char *destination_expected)
{
    char buffer[256];
    char *source = 0;
    char *destination = 0;
    size_t length = strlen(input);
    assert(length < sizeof(buffer));
    memcpy(buffer, input, length + 1U);
    assert(vanta_shell_parse_two_path_arguments(buffer, &source,
                                                 &destination));
    assert(strcmp(source, source_expected) == 0);
    assert(strcmp(destination, destination_expected) == 0);
}

static void reject_two(const char *input)
{
    char buffer[256];
    char *source = 0;
    char *destination = 0;
    size_t length = strlen(input);
    assert(length < sizeof(buffer));
    memcpy(buffer, input, length + 1U);
    assert(!vanta_shell_parse_two_path_arguments(buffer, &source,
                                                  &destination));
}

int main(void)
{
    expect_one("notes.txt", "notes.txt");
    expect_one("  notes.txt  ", "notes.txt");
    expect_one("\t\"my notes.txt\"\t", "my notes.txt");
    expect_one("'Finnish ä and spaces.txt'", "Finnish ä and spaces.txt");
    expect_one("my\\ notes.txt", "my notes.txt");
    expect_one("\"a\\\"b.txt\"", "a\"b.txt");
    expect_one("'literal \\ slash'", "literal  slash");

    reject_one("");
    reject_one("   ");
    reject_one("\"\"");
    reject_one("'unterminated");
    reject_one("dangling\\");
    reject_one("one.txt two.txt");
    reject_one("\"quoted\"suffix");

    expect_two("source.txt destination.txt", "source.txt", "destination.txt");
    expect_two("\"source file.txt\" 'destination file.txt'",
               "source file.txt", "destination file.txt");
    expect_two("dir\\ with\\ spaces/file.txt out\\ file.txt",
               "dir with spaces/file.txt", "out file.txt");
    reject_two("source.txt");
    reject_two("source.txt destination.txt extra.txt");
    reject_two("\"unterminated destination.txt");
    reject_two("source.txt \"\"");

    puts("Shell path argument tests passed");
    return 0;
}
