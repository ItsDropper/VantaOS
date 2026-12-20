/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#include <vanta/gui.h>
#include <vanta/theme.h>
#include <vanta/design.h>
#include <vanta/path.h>
#include <vanta/shell_path.h>

#define PROCESS_USER_MAX_ARGS 16U
#define LINE_CAPACITY 256U
#define LIST_CAPACITY 2048U
#define IO_CHUNK 256U
#define KERNEL_OUTPUT_CAPACITY 2048U
#define OUTPUT_LINES 512U
#define OUTPUT_COLUMNS (VANTA_GUI_TEXT_MAX + 1U)
#define DISPLAY_LINES 13U
#define HISTORY_ENTRIES 16U
#define WINDOW_WIDTH 760U
#define WINDOW_HEIGHT 460U

static vanta_theme_t current_theme;
static vanta_design_t design;
#define COLOR_SELECTION vanta_theme_selection_color(&current_theme)
#define COLOR_SELECTION_TEXT vanta_design_on_color(COLOR_SELECTION)
#define COLOR_TEXT vanta_theme_text_color(&current_theme)
#define COLOR_MUTED vanta_theme_muted_color(&current_theme)
#define COLOR_SURFACE vanta_theme_surface_color(&current_theme)
#define COLOR_BORDER vanta_theme_border_color(&current_theme)
#define COLOR_ACCENT vanta_theme_accent_color(&current_theme)

#define PATH_CAPACITY 256U
static char current_directory[PATH_CAPACITY] = "/";
static char line[LINE_CAPACITY];
static char history[HISTORY_ENTRIES][LINE_CAPACITY];
static size_t history_count;
static size_t history_start;
static size_t history_position;
static int history_browsing;
static char list_buffer[LIST_CAPACITY];
static char io_buffer[IO_CHUNK];
static char kernel_output[KERNEL_OUTPUT_CAPACITY];
static char output[OUTPUT_LINES][OUTPUT_COLUMNS];
static size_t output_count = 1U;
static size_t output_start;
static size_t input_length;
static size_t prompt_length;
static size_t output_scroll_offset;
static vanta_gui_draw_command_t commands[VANTA_GUI_MAX_COMMANDS];
static uint32_t command_count;
static uint32_t window_id;
static char clipboard[VANTA_CLIPBOARD_CAPACITY];
static size_t clipboard_length;
static size_t selection_anchor_line;
static size_t selection_anchor_column;
static size_t selection_end_line;
static size_t selection_end_column;
static size_t last_click_line = (size_t)-1;
static size_t last_click_column = (size_t)-1;
static int selection_active;
static int selection_dragging;

static void write_text(const char* text);

static size_t string_length(const char* text)
{
    size_t length = 0U;
    while (text && text[length])
        length++;
    return length;
}

static int string_equals(const char* left, const char* right)
{
    size_t i = 0U;
    if (!left || !right)
        return 0;
    while (left[i] && right[i] && left[i] == right[i])
        i++;
    return left[i] == right[i];
}

static int starts_with(const char* text, const char* prefix)
{
    size_t i = 0U;
    while (prefix[i])
    {
        if (text[i] != prefix[i])
            return 0;
        i++;
    }
    return 1;
}

static int resolve_path(const char* input, char* output, size_t capacity)
{
    return vanta_path_resolve(input, current_directory, output, capacity);
}

static void command_change_directory(const char* path)
{
    char resolved[PATH_CAPACITY];
    vanta_file_info_t info;
    if (!resolve_path(path, resolved, sizeof(resolved)))
    {
        write_text("cd: invalid or overlong path\n");
        return;
    }
    if (vanta_stat_path(resolved, &info) < 0 || info.type != 2U)
    {
        write_text("cd: directory not found\n");
        return;
    }
    size_t length = string_length(resolved);
    for (size_t i = 0U; i <= length; ++i)
        current_directory[i] = resolved[i];
}

static void clear_line(size_t index)
{
    for (size_t i = 0U; i < OUTPUT_COLUMNS; i++)
        output[index][i] = '\0';
}

/* Map a retained logical line to its ring-buffer slot. Keeping scrollback in
   a ring avoids copying 40 KiB of history every time output reaches capacity. */
static size_t output_slot(size_t logical_line)
{
    return (output_start + logical_line) % OUTPUT_LINES;
}

static char* output_line(size_t logical_line)
{
    return output[output_slot(logical_line)];
}

static void output_newline(void)
{
    if (output_count < OUTPUT_LINES)
    {
        output_count++;
        clear_line(output_slot(output_count - 1U));
    }
    else
    {
        /* Selection indices refer to logical history lines. Once the ring
           drops its oldest row, discard a selection rather than copying a
           different line under stale coordinates. */
        selection_active = 0;
        selection_dragging = 0;
        output_start = (output_start + 1U) % OUTPUT_LINES;
        clear_line(output_slot(output_count - 1U));
    }

    /* Keep the current viewport anchored while output arrives. */
    if (output_scroll_offset != 0U)
    {
        size_t maximum = output_count > DISPLAY_LINES ?
            output_count - DISPLAY_LINES : 0U;
        if (output_scroll_offset < maximum)
            output_scroll_offset++;
    }
}

static void output_character(char value)
{
    if (value == '\r')
        return;
    if (value == '\n')
    {
        output_newline();
        return;
    }

    char* row_text = output_line(output_count - 1U);
    size_t length = string_length(row_text);
    if (length >= OUTPUT_COLUMNS - 1U)
    {
        output_newline();
        row_text = output_line(output_count - 1U);
        length = 0U;
    }
    row_text[length] = value;
    row_text[length + 1U] = '\0';
}

static void output_backspace(void)
{
    char* row_text = output_line(output_count - 1U);
    size_t length = string_length(row_text);
    if (length > prompt_length)
        row_text[length - 1U] = '\0';
}

static void write_text(const char* text)
{
    for (size_t i = 0U; text && text[i]; i++)
        output_character(text[i]);
}

static void write_bytes(const char* text, size_t length)
{
    for (size_t i = 0U; text && i < length; i++)
        output_character(text[i]);
}

static void render_add_rect(int32_t x, int32_t y, int32_t width,
                            int32_t height, uint32_t color)
{
    design.count = command_count;
    if (vanta_design_rect(&design, x, y, width, height, color))
        command_count = (uint32_t)design.count;
}

static void render_add_panel(int32_t x, int32_t y, int32_t width, int32_t height)
{
    design.count = command_count;
    if (vanta_design_panel(&design, x, y, width, height))
        command_count = (uint32_t)design.count;
}

static void render_add_squircle(int32_t x, int32_t y, int32_t width,
                                int32_t height, uint32_t radius,
                                uint32_t color)
{
    design.count = command_count;
    if (vanta_design_squircle_rect(&design, x, y, width, height,
                                   radius, color))
        command_count = (uint32_t)design.count;
}

static void render_add_text(int32_t x, int32_t y, const char* text,
                            uint32_t color)
{
    design.count = command_count;
    if (vanta_design_text(&design, x, y, text, color, 1U))
        command_count = (uint32_t)design.count;
}

static void render_line_with_selection(size_t logical_line, int y)
{
    const char* text = output_line(logical_line);
    size_t length = string_length(text);
    if (length == 0U)
        return;
    if (!selection_active)
    {
        render_add_text(16, y, text, COLOR_TEXT);
        return;
    }

    size_t first_line = selection_anchor_line;
    size_t first_column = selection_anchor_column;
    size_t last_line = selection_end_line;
    size_t last_column = selection_end_column;
    if (first_line > last_line ||
        (first_line == last_line && first_column > last_column))
    {
        size_t t = first_line; first_line = last_line; last_line = t;
        t = first_column; first_column = last_column; last_column = t;
    }
    if (logical_line < first_line || logical_line > last_line)
    {
        render_add_text(16, y, text, COLOR_TEXT);
        return;
    }
    size_t begin = logical_line == first_line ? first_column : 0U;
    size_t end = logical_line == last_line ? last_column : length;
    if (begin > length) begin = length;
    if (end > length) end = length;
    if (end < begin) end = begin;
    size_t selected_end = end;
    if (selected_end > begin)
        render_add_squircle(16 + (int32_t)begin * 8, y,
                            (int32_t)(selected_end - begin) * 8, 16,
                            VANTA_DESIGN_RADIUS_SMALL, COLOR_SELECTION);

    /*
     * Keep the glyph run intact while selection changes. Splitting it into
     * prefix/selected/suffix draw commands caused visible horizontal shifts
     * as the selection endpoints moved; the highlight is a background layer.
     */
    render_add_text(16, y, text, COLOR_TEXT);
}

static void terminal_pointer_select(int32_t x, int32_t y, int extend)
{
    size_t end = output_count - output_scroll_offset;
    size_t first = end > DISPLAY_LINES ? end - DISPLAY_LINES : 0U;
    if (y < 42 || y >= 42 + (int32_t)DISPLAY_LINES * 22 ||
        x < 16 || y >= 330)
    {
        if (!extend)
            selection_dragging = 0;
        return;
    }
    size_t logical_line = first + (size_t)(y - 42) / 22U;
    if (logical_line >= end)
        logical_line = end == 0U ? 0U : end - 1U;
    const char* text = output_line(logical_line);
    size_t length = string_length(text);
    size_t column = (size_t)(x - 16) / 8U;
    if (column > length) column = length;

    if (!extend)
    {
        if (last_click_line == logical_line && last_click_column != (size_t)-1 &&
            (column > last_click_column ? column - last_click_column :
             last_click_column - column) <= 2U && length > 0U)
        {
            size_t at = column == length && column > 0U ? column - 1U : column;
            while (at > 0U &&
                   ((text[at - 1U] >= 'a' && text[at - 1U] <= 'z') ||
                    (text[at - 1U] >= 'A' && text[at - 1U] <= 'Z') ||
                    (text[at - 1U] >= '0' && text[at - 1U] <= '9') ||
                    text[at - 1U] == '_'))
                at--;
            size_t word_end = at;
            while (word_end < length &&
                   ((text[word_end] >= 'a' && text[word_end] <= 'z') ||
                    (text[word_end] >= 'A' && text[word_end] <= 'Z') ||
                    (text[word_end] >= '0' && text[word_end] <= '9') ||
                    text[word_end] == '_'))
                word_end++;
            if (word_end > at)
            {
                selection_anchor_line = logical_line;
                selection_anchor_column = at;
                selection_end_line = logical_line;
                selection_end_column = word_end;
                selection_active = 1;
                selection_dragging = 0;
                last_click_line = (size_t)-1;
                last_click_column = (size_t)-1;
                return;
            }
        }
        selection_anchor_line = logical_line;
        selection_anchor_column = column;
        selection_end_line = logical_line;
        selection_end_column = column;
        selection_active = 1;
        selection_dragging = 1;
        last_click_line = logical_line;
        last_click_column = column;
    }
    else if (selection_dragging)
    {
        selection_end_line = logical_line;
        selection_end_column = column;
    }
}

static void terminal_copy_selection(void)
{
    if (!selection_active)
        return;
    clipboard_length = 0U;
    size_t first_line = selection_anchor_line;
    size_t first_column = selection_anchor_column;
    size_t last_line = selection_end_line;
    size_t last_column = selection_end_column;
    if (first_line > last_line ||
        (first_line == last_line && first_column > last_column))
    {
        size_t t = first_line; first_line = last_line; last_line = t;
        t = first_column; first_column = last_column; last_column = t;
    }
    if (last_line >= output_count)
        last_line = output_count - 1U;
    for (size_t row = first_line; row <= last_line &&
         clipboard_length + 2U < sizeof(clipboard); ++row)
    {
        const char* text = output_line(row);
        size_t length = string_length(text);
        size_t begin = row == first_line ? first_column : 0U;
        size_t end = row == last_line ? last_column : length;
        if (begin > length) begin = length;
        if (end > length) end = length;
        if (end < begin) end = begin;
        for (size_t i = begin; i < end &&
             clipboard_length + 2U < sizeof(clipboard); ++i)
            clipboard[clipboard_length++] = text[i];
        if (row != last_line && clipboard_length + 2U < sizeof(clipboard))
            clipboard[clipboard_length++] = '\n';
    }
    clipboard[clipboard_length] = '\0';
    (void)vanta_clipboard_set(clipboard, clipboard_length);
}

static void terminal_paste_clipboard(void)
{
    long available = vanta_clipboard_get(clipboard, sizeof(clipboard));
    if (available < 0)
        return;
    clipboard_length = (size_t)available;
    for (size_t i = 0U; i < clipboard_length &&
         input_length + 1U < sizeof(line) &&
         input_length + prompt_length < OUTPUT_COLUMNS - 1U; ++i)
    {
        char ch = clipboard[i];
        if (ch == '\n' || ch == '\r')
            continue;
        line[input_length++] = ch;
        line[input_length] = '\0';
        output_character(ch);
    }
}

static void render(void)
{
    command_count = 0U;
    vanta_design_init(&design, commands, VANTA_GUI_MAX_COMMANDS, &current_theme);
    render_add_panel(8, 8, 720, 330);
    render_add_rect(8, 8, 720, 2, COLOR_ACCENT);
    render_add_text(16, 16, "VantaOS Terminal | user + kernel shell", COLOR_TEXT);

    size_t end = output_count - output_scroll_offset;
    size_t first = end > DISPLAY_LINES ? end - DISPLAY_LINES : 0U;
    int y = 42;
    /* Client height is WINDOW_HEIGHT - GUI titlebar and bottom inset:
     * 460 - 50 - 8 = 402. Keep every 16px text line inside that bound.
     */
    for (size_t i = first; i < end && y + 16 <= 402; i++)
    {
        if (output_line(i)[0])
            render_line_with_selection(i, y);
        y += 22;
    }

    render_add_rect(8, 344, 720, 1, COLOR_BORDER);
    render_add_text(16, 350, "Drag to select | double-click word | Ctrl+C copy | Ctrl+V paste",
                    COLOR_MUTED);
    render_add_text(16, 374, "Mouse wheel / PgUp / PgDn scrollback | type exit to close", COLOR_MUTED);
    (void)vanta_gui_draw(window_id, commands, command_count);
}

static void prompt(void)
{
    write_text("vanta:");
    write_text(current_directory);
    write_text(" $ ");
    prompt_length = string_length(output_line(output_count - 1U));
}

static void command_help(void)
{
    write_text("VantaOS user terminal commands:\n");
    write_text("  help                 Show this command list\n");
    write_text("  about                Show terminal information\n");
    write_text("  pwd                  Show the current VFS location\n");
    write_text("  cd <directory>       Change the current VFS directory\n");
    write_text("  ls [path]            List a VFS directory\n");
    write_text("  cat <path>           Print a VFS file\n");
    write_text("  mkdir <path>         Create a directory\n");
    write_text("  touch <path>         Create an empty file (does not modify existing files)\n");
    write_text("  rm <file>            Remove a file (directories are refused)\n");
    write_text("  cp <src> <dst>       Copy a file without overwriting the destination\n");
    write_text("  mv <src> <dst>       Rename/move a file or directory without overwriting\n");
    write_text("  Quote paths with spaces using single/double quotes; backslash escapes the next byte\n");
    write_text("  echo <text>          Print text\n");
    write_text("  exec <elf> [args...] Run a user ELF and wait for it\n");
    write_text("  curl <URL>           Fetch an HTTP URL and print its body\n");
    write_text("  curl -o <file> <URL> Download an HTTP response to a VFS file\n");
    write_text("  net status           Show network interfaces and counters\n");
    write_text("  net adapters         List detected PCI network adapters\n");
    write_text("  net connect          Configure networking with DHCP\n");
    write_text("  net dns/ping/ping6   Resolve names and test network reachability\n");
    write_text("  net http <URL>       Fetch a plain-HTTP response\n");
    write_text("  net config ...       Configure static IPv4\n");
    write_text("  net poll             Poll network receive queues\n");
    write_text("  ps                   List running processes\n");
    write_text("  specs/boot/uptime    Show system and boot information\n");
    write_text("  mem/storage          Show memory and storage status\n");
    write_text("  history              Show recent shell commands\n");
    write_text("  stat <path>          Show VFS metadata\n");
    write_text("  write <path> <text>  Write a VFS file\n");
    write_text("  parttool list        List detected block devices and partitions\n");
    write_text("  curl supports plain HTTP only; HTTPS/TLS is not implemented.\n");
    write_text("  kernel fault         Trigger a test page fault (dangerous)\n");
    write_text("  kernel heap          Run the kernel heap diagnostic\n");
    write_text("  kernel reboot        Restart VantaOS\n");
    write_text("  kernel kill ...      Terminate a process (privileged)\n");
    write_text("  kernel <command>     Run other supported kernel-shell commands\n");
    write_text("  Most system and network commands work without this prefix.\n");
    write_text("  Only privileged or destructive operations require kernel.\n");
    write_text("  clear                Clear visible terminal history\n");
    write_text("  exit                 Close the terminal\n");
    write_text("  Up / Down            Recall the last 16 commands\n");
    write_text("  Mouse wheel / PgUp   Scroll retained output\n");
    write_text("Paths refer to VantaOS, not files on the host computer.\n");
}

static void command_list(const char* path)
{
    char resolved[PATH_CAPACITY];
    if (!resolve_path(path && path[0] ? path : current_directory,
                      resolved, sizeof(resolved)))
    {
        write_text("ls: invalid or overlong path\n");
        return;
    }
    long result = vanta_listdir(resolved, list_buffer, sizeof(list_buffer));
    if (result < 0)
    {
        write_text("ls: cannot list path (");
        if (result == -2)
            write_text("not found");
        else if (result == -22)
            write_text("invalid path or output too small");
        else
            write_text("I/O error");
        write_text(")\n");
        return;
    }
    if (result == 0)
        write_text("(empty)\n");
    else
        write_bytes(list_buffer, (size_t)result);
}

static void command_cat(const char* path)
{
    char resolved[PATH_CAPACITY];
    if (!resolve_path(path, resolved, sizeof(resolved)))
    {
        write_text("cat: invalid or overlong path\n");
        return;
    }
    long fd = vanta_open(resolved, VANTA_OPEN_READ);
    if (fd < 0)
    {
        write_text("cat: file not found or not readable\n");
        return;
    }

    for (;;)
    {
        long count = vanta_read((int)fd, io_buffer, sizeof(io_buffer));
        if (count < 0)
        {
            write_text("cat: read failed\n");
            break;
        }
        if (count == 0)
            break;
        write_bytes(io_buffer, (size_t)count);
    }
    (void)vanta_close((int)fd);
    write_text("\n");
}

static int split_two_paths(char* arguments, char** source,
                           char** destination)
{
    return vanta_shell_parse_two_path_arguments(arguments, source,
                                                  destination);
}

static void command_make_directory(const char* path)
{
    char resolved[PATH_CAPACITY];
    if (!resolve_path(path, resolved, sizeof(resolved)))
    {
        write_text("mkdir: invalid or overlong path\n");
        return;
    }
    path = resolved;
    if (!path || !path[0])
    {
        write_text("mkdir: usage: mkdir <path>\n");
        return;
    }
    if (vanta_create_directory(path) < 0)
    {
        write_text("mkdir: could not create directory; check path and permissions\n");
        return;
    }
    write_text("Directory created\n");
}

static void command_touch(const char* path)
{
    char resolved[PATH_CAPACITY];
    vanta_file_info_t info;
    if (!resolve_path(path, resolved, sizeof(resolved)))
    {
        write_text("touch: invalid or overlong path\n");
        return;
    }
    path = resolved;
    if (!path || !path[0])
    {
        write_text("touch: usage: touch <path>\n");
        return;
    }
    if (vanta_stat_path(path, &info) == 0)
    {
        write_text("touch: path already exists\n");
        return;
    }
    if (vanta_create_file(path) < 0)
    {
        write_text("touch: could not create file\n");
        return;
    }
    write_text("File created\n");
}

static void command_remove_file(const char* path)
{
    char resolved[PATH_CAPACITY];
    vanta_file_info_t info;
    if (!resolve_path(path, resolved, sizeof(resolved)))
    {
        write_text("rm: invalid or overlong path\n");
        return;
    }
    path = resolved;
    if (!path || !path[0])
    {
        write_text("rm: usage: rm <file>\n");
        return;
    }
    if (vanta_stat_path(path, &info) < 0)
    {
        write_text("rm: path not found\n");
        return;
    }
    if (info.type == 2U)
    {
        write_text("rm: directories are not removed by this command\n");
        return;
    }
    if (vanta_delete_path(path) < 0)
    {
        write_text("rm: could not remove file\n");
        return;
    }
    write_text("File removed\n");
}

static void command_move_path(char* arguments)
{
    char* source = 0;
    char* destination = 0;
    char resolved_source[PATH_CAPACITY], resolved_destination[PATH_CAPACITY];
    if (!split_two_paths(arguments, &source, &destination))
    {
        write_text("mv: usage: mv <source> <destination>\n");
        return;
    }
    if (!resolve_path(source, resolved_source, sizeof(resolved_source)) ||
        !resolve_path(destination, resolved_destination, sizeof(resolved_destination)))
    {
        write_text("mv: invalid or overlong path\n");
        return;
    }
    if (vanta_rename_path(resolved_source, resolved_destination) < 0)
    {
        write_text("mv: rename failed; destination may exist or path may be invalid\n");
        return;
    }
    write_text("Move completed\n");
}

static int write_all_file(int descriptor, const char* buffer, size_t length)
{
    size_t written = 0U;
    while (written < length)
    {
        long count = vanta_file_write(descriptor, buffer + written, length - written);
        if (count <= 0 || (size_t)count > length - written)
            return 0;
        written += (size_t)count;
    }
    return 1;
}

static void command_copy_file(char* arguments)
{
    char* source_path = 0;
    char* destination_path = 0;
    char resolved_source[PATH_CAPACITY], resolved_destination[PATH_CAPACITY];
    vanta_file_info_t source_info, destination_info;
    if (!split_two_paths(arguments, &source_path, &destination_path))
    {
        write_text("cp: usage: cp <source-file> <destination-file>\n");
        return;
    }
    if (!resolve_path(source_path, resolved_source, sizeof(resolved_source)) ||
        !resolve_path(destination_path, resolved_destination, sizeof(resolved_destination)))
    {
        write_text("cp: invalid or overlong path\n");
        return;
    }
    source_path = resolved_source;
    destination_path = resolved_destination;
    if (vanta_stat_path(source_path, &source_info) < 0 || source_info.type != 1U)
    {
        write_text("cp: source is not a readable regular file\n");
        return;
    }
    if (vanta_stat_path(destination_path, &destination_info) == 0)
    {
        write_text("cp: destination exists; refusing to overwrite\n");
        return;
    }
    long input = vanta_open(source_path, VANTA_OPEN_READ);
    if (input < 0)
    {
        write_text("cp: could not open source file\n");
        return;
    }
    if (vanta_create_file(destination_path) < 0)
    {
        (void)vanta_close((int)input);
        write_text("cp: could not create destination file\n");
        return;
    }
    long output = vanta_open(destination_path,
                             VANTA_OPEN_WRITE | VANTA_OPEN_TRUNCATE);
    if (output < 0)
    {
        (void)vanta_close((int)input);
        (void)vanta_delete_path(destination_path);
        write_text("cp: could not open destination file\n");
        return;
    }

    int ok = 1;
    for (;;)
    {
        long count = vanta_read((int)input, io_buffer, sizeof(io_buffer));
        if (count < 0)
        {
            ok = 0;
            break;
        }
        if (count == 0)
            break;
        if ((size_t)count > sizeof(io_buffer) ||
            !write_all_file((int)output, io_buffer, (size_t)count))
        {
            ok = 0;
            break;
        }
    }
    if (vanta_close((int)input) < 0)
        ok = 0;
    if (vanta_close((int)output) < 0)
        ok = 0;
    if (!ok)
    {
        (void)vanta_delete_path(destination_path);
        write_text("cp: copy failed; incomplete destination removed\n");
        return;
    }
    write_text("Copy completed\n");
}

static void command_exec(char* command)
{
    const char* arguments[PROCESS_USER_MAX_ARGS];
    size_t argc = 0U;
    char* cursor = command;

    while (*cursor == ' ')
        cursor++;
    while (*cursor && argc < PROCESS_USER_MAX_ARGS)
    {
        arguments[argc++] = cursor;
        while (*cursor && *cursor != ' ')
            cursor++;
        if (!*cursor)
            break;
        *cursor++ = '\0';
        while (*cursor == ' ')
            cursor++;
    }

    if (argc == 0U)
    {
        write_text("exec: usage: exec /path/to/program.elf [args...]\n");
        return;
    }

    char resolved_program[PATH_CAPACITY];
    if (!resolve_path(arguments[0], resolved_program, sizeof(resolved_program)))
    {
        write_text("exec: invalid or overlong executable path\n");
        return;
    }
    arguments[0] = resolved_program;
    long child = vanta_spawn(resolved_program, arguments, argc);
    if (child < 0)
    {
        write_text("exec: could not start ELF program (");
        if (child == -2)
            write_text("not found");
        else if (child == -8)
            write_text("invalid ELF");
        else
            write_text("spawn error");
        write_text(")\n");
        return;
    }

    int32_t status = 0;
    long waited = vanta_waitpid((int)child, &status);
    if (waited < 0)
    {
        write_text("exec: child wait failed\n");
        return;
    }

    write_text("Process exited with status ");
    char digits[12];
    size_t used = 0U;
    uint32_t value = status < 0 ? 0U - (uint32_t)status : (uint32_t)status;
    do
    {
        digits[used++] = (char)('0' + value % 10U);
        value /= 10U;
    } while (value && used < sizeof(digits));
    if (status < 0)
        write_text("-");
    while (used)
        output_character(digits[--used]);
    write_text("\n");
}

static void command_kernel(const char* command)
{
    long result = vanta_kernel_command(command, kernel_output,
                                       sizeof(kernel_output));
    if (result < 0)
    {
        write_text("kernel: command rejected or failed (");
        if (result == -1)
            write_text("terminal process required");
        else if (result == -22)
            write_text("invalid command or output size");
        else if (result == -14)
            write_text("invalid memory range");
        else
            write_text("kernel error");
        write_text(")\n");
        return;
    }

    size_t length = (size_t)result;
    if (length >= sizeof(kernel_output))
        length = sizeof(kernel_output) - 1U;
    kernel_output[length] = '\0';
    /* The legacy kernel shell prints its own prompt; the GUI terminal owns
       the visible prompt, so suppress that final prompt character. */
    if (length > 0U && kernel_output[length - 1U] == '>')
        kernel_output[--length] = '\0';
    write_text(kernel_output);
    if (length == 0U || kernel_output[length - 1U] != '\n')
        write_text("\n");
}

static void history_store(const char* command)
{
    if (!command || !command[0])
        return;

    size_t slot;
    if (history_count < HISTORY_ENTRIES)
    {
        slot = (history_start + history_count) % HISTORY_ENTRIES;
        history_count++;
    }
    else
    {
        history_start = (history_start + 1U) % HISTORY_ENTRIES;
        slot = (history_start + history_count - 1U) % HISTORY_ENTRIES;
    }

    size_t i = 0U;
    while (i + 1U < LINE_CAPACITY && command[i])
    {
        history[slot][i] = command[i];
        i++;
    }
    history[slot][i] = '\0';
    history_position = history_count;
    history_browsing = 0;
}

/* Replace the editable command without leaving stale characters on screen. */
static void history_recall(size_t position)
{
    if (position > history_count)
        position = history_count;

    while (input_length > 0U)
    {
        input_length--;
        output_backspace();
    }
    for (size_t i = 0U; i < sizeof(line); i++)
        line[i] = '\0';

    if (position < history_count)
    {
        size_t slot = (history_start + position) % HISTORY_ENTRIES;
        size_t i = 0U;
        while (i + 1U < sizeof(line) && history[slot][i])
        {
            line[i] = history[slot][i];
            output_character(line[i]);
            i++;
        }
        input_length = i;
    }

    history_position = position;
    history_browsing = position < history_count;
    render();
}

static int command_word_is(const char* command, const char* word)
{
    size_t length = string_length(word);
    return starts_with(command, word) &&
           (command[length] == '\0' || command[length] == ' ');
}

static int command_requires_kernel_prefix(const char* command)
{
    return command_word_is(command, "fault") ||
           command_word_is(command, "heap") ||
           command_word_is(command, "reboot") ||
           command_word_is(command, "kill");
}

static int command_is_kernel_passthrough(const char* command)
{
    return command_word_is(command, "ps") ||
           command_word_is(command, "specs") ||
           command_word_is(command, "boot") ||
           command_word_is(command, "uptime") ||
           command_word_is(command, "mem") ||
           command_word_is(command, "history") ||
           command_word_is(command, "storage") ||
           command_word_is(command, "stat") ||
           command_word_is(command, "write") ||
           string_equals(command, "parttool list");
}

static void execute_line(char* command)
{
    while (*command == ' ')
        command++;
    if (!*command)
        return;

    if (string_equals(command, "help"))
        command_help();
    else if (string_equals(command, "about"))
        write_text("VantaOS Terminal - ring-3 application using the GUI syscall ABI.\n");
    else if (string_equals(command, "pwd"))
    {
        write_text(current_directory);
        write_text("\n");
    }
    else if (string_equals(command, "cd"))
        command_change_directory("/");
    else if (starts_with(command, "cd "))
    {
        char *path = 0;
        if (vanta_shell_parse_path_argument(command + 3, &path))
            command_change_directory(path);
        else
            write_text("cd: usage: cd <directory> (quote paths containing spaces)\\n");
    }
    else if (string_equals(command, "ls"))
        command_list(current_directory);
    else if (starts_with(command, "ls "))
    {
        char *path = 0;
        if (vanta_shell_parse_path_argument(command + 3, &path))
            command_list(path);
        else
            write_text("ls: usage: ls [path] (quote paths containing spaces)\\n");
    }
    else if (starts_with(command, "cat "))
    {
        char *path = 0;
        if (vanta_shell_parse_path_argument(command + 4, &path))
            command_cat(path);
        else
            write_text("cat: usage: cat <path> (quote paths containing spaces)\\n");
    }
    else if (starts_with(command, "mkdir "))
    {
        char *path = 0;
        if (vanta_shell_parse_path_argument(command + 6, &path))
            command_make_directory(path);
        else
            write_text("mkdir: usage: mkdir <path> (quote paths containing spaces)\\n");
    }
    else if (starts_with(command, "touch "))
    {
        char *path = 0;
        if (vanta_shell_parse_path_argument(command + 6, &path))
            command_touch(path);
        else
            write_text("touch: usage: touch <path> (quote paths containing spaces)\\n");
    }
    else if (starts_with(command, "rm "))
    {
        char *path = 0;
        if (vanta_shell_parse_path_argument(command + 3, &path))
            command_remove_file(path);
        else
            write_text("rm: usage: rm <file> (quote paths containing spaces)\\n");
    }
    else if (starts_with(command, "cp "))
        command_copy_file(command + 3);
    else if (starts_with(command, "mv "))
        command_move_path(command + 3);
    else if (starts_with(command, "echo "))
    {
        write_text(command + 5);
        write_text("\n");
    }
    else if (starts_with(command, "exec "))
        command_exec(command + 5);
    else if (command_requires_kernel_prefix(command))
    {
        write_text("This operation requires explicit kernel access. Use: kernel ");
        write_text(command);
        write_text("\n");
    }
    else if (starts_with(command, "kernel "))
        command_kernel(command + 7);
    else if (starts_with(command, "curl ") || starts_with(command, "net ") ||
             command_is_kernel_passthrough(command))
        command_kernel(command);
    else if (string_equals(command, "clear"))
    {
        for (size_t i = 0U; i < OUTPUT_LINES; i++)
            clear_line(i);
        output_start = 0U;
        output_count = 1U;
        output_scroll_offset = 0U;
        selection_active = 0;
        selection_dragging = 0;
        prompt_length = 0U;
        write_text("VantaOS Terminal - ring-3 shell\n");
    }
    else if (string_equals(command, "exit"))
    {
        (void)vanta_gui_close_window(window_id);
        vanta_exit(0);
    }
    else
    {
        write_text("Unknown command: ");
        write_text(command);
        write_text("\nType 'help' to list available commands.\n");
    }
}

static void close_app(void)
{
    if (window_id != 0U)
        (void)vanta_gui_close_window(window_id);
    vanta_exit(0);
}

int main(int argc, char** argv)
{
    (void)argc;
    (void)argv;
    current_theme = vanta_theme_load();

    vanta_gui_window_request_t request = {
        .width = WINDOW_WIDTH,
        .height = WINDOW_HEIGHT,
        .title = "Terminal"
    };
    long created = vanta_gui_create_window(&request);
    if (created <= 0)
        vanta_exit(3);
    window_id = (uint32_t)created;

    write_text("VantaOS Terminal - ring-3 shell\n");
    write_text("Type 'help' to list commands.\n");
    prompt();
    render();

    for (;;)
    {
        vanta_gui_event_t event;
        long result = vanta_gui_wait_event(window_id, &event);
        if (result < 0)
            close_app();
        if (result == 0)
        {
            continue;
        }
        if (event.type == VANTA_GUI_EVENT_CLOSE_REQUEST)
            close_app();
        if (event.type == VANTA_GUI_EVENT_THEME_CHANGED)
        {
            current_theme = vanta_theme_load();
            render();
            continue;
        }

        if (event.type == VANTA_GUI_EVENT_POINTER_WHEEL)
        {
            if (event.x >= 16 && event.x < 728 &&
                event.y >= 42 && event.y < 330)
            {
                /* Match conventional desktop scrolling: wheel-up moves to newer output. */
                int64_t delta = -(int64_t)(int32_t)event.value;
                size_t amount = (size_t)(delta > 0 ? delta : -delta) * 3U;
                size_t maximum = output_count > DISPLAY_LINES ?
                    output_count - DISPLAY_LINES : 0U;
                if (output_scroll_offset > maximum)
                    output_scroll_offset = maximum;
                if (delta > 0)
                {
                    if (amount > maximum - output_scroll_offset)
                        output_scroll_offset = maximum;
                    else
                        output_scroll_offset += amount;
                }
                else if (delta < 0)
                {
                    output_scroll_offset =
                        output_scroll_offset > amount ?
                        output_scroll_offset - amount : 0U;
                }
                render();
            }
            continue;
        }
        if (event.type == VANTA_GUI_EVENT_POINTER_DOWN && event.value == 1U)
        {
            terminal_pointer_select(event.x, event.y, 0);
            render();
            continue;
        }
        if (event.type == VANTA_GUI_EVENT_POINTER_MOVE && event.value == 1U)
        {
            terminal_pointer_select(event.x, event.y, 1);
            render();
            continue;
        }
        if (event.type == VANTA_GUI_EVENT_POINTER_UP)
        {
            terminal_pointer_select(event.x, event.y, 1);
            selection_dragging = 0;
            render();
            continue;
        }
        if (event.type != VANTA_GUI_EVENT_KEY)
            continue;

        uint32_t key = event.value;
        if ((event.reserved & VANTA_GUI_MOD_CTRL) != 0U)
        {
            if (key == 'c' || key == 'C' || key == 3U)
            {
                terminal_copy_selection();
                render();
                continue;
            }
            if (key == 'v' || key == 'V' || key == 22U)
            {
                terminal_paste_clipboard();
                render();
                continue;
            }
            if (key == 'a' || key == 'A' || key == 1U)
            {
                selection_anchor_line = 0U;
                selection_anchor_column = 0U;
                selection_end_line = output_count - 1U;
                selection_end_column = string_length(output_line(output_count - 1U));
                selection_active = 1;
                selection_dragging = 0;
                render();
                continue;
            }
        }
        if (key == VANTA_GUI_KEY_PAGE_UP)
        {
            size_t maximum = output_count > DISPLAY_LINES ?
                output_count - DISPLAY_LINES : 0U;
            if (output_scroll_offset + 8U > maximum)
                output_scroll_offset = maximum;
            else
                output_scroll_offset += 8U;
            render();
            continue;
        }
        if (key == VANTA_GUI_KEY_PAGE_DOWN)
        {
            output_scroll_offset = output_scroll_offset > 8U ?
                output_scroll_offset - 8U : 0U;
            render();
            continue;
        }
        if (key == VANTA_GUI_KEY_UP)
        {
            if (history_count != 0U && history_position > 0U)
                history_recall(history_position - 1U);
            continue;
        }
        if (key == VANTA_GUI_KEY_DOWN)
        {
            if (history_browsing && history_position < history_count)
                history_recall(history_position + 1U);
            continue;
        }
        if (key == '\r' || key == '\n')
        {
            output_character('\n');
            line[input_length] = '\0';
            prompt_length = 0U;
            history_store(line);
            execute_line(line);
            for (size_t i = 0U; i < sizeof(line); i++)
                line[i] = '\0';
            input_length = 0U;
            prompt();
            render();
        }
        else if (key == '\b' || key == 127U)
        {
            if (input_length > 0U)
            {
                input_length--;
                line[input_length] = '\0';
                output_backspace();
                render();
            }
        }
        else if (key >= 32U && key <= 126U &&
                 input_length + prompt_length < OUTPUT_COLUMNS - 1U)
        {
            output_scroll_offset = 0U;
            line[input_length++] = (char)key;
            line[input_length] = '\0';
            output_character((char)key);
            render();
        }
    }
}