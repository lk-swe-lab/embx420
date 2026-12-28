#define _GNU_SOURCE
#include "cmd_cat.h"   /* cmd_cat_spec, cmd_spec_t, FILE. */
#include "cmd_metadata.h" /* cmd_help_export. */
#include <argtable3.h> /* Argument definitions, parsing, help, and cleanup. */
#include <errno.h>     /* errno, EINTR, EIO, EOVERFLOW. */
#include <fcntl.h>     /* fcntl, F_GETFL, open and open flags. */
#include <inttypes.h>  /* uintmax_t, PRIuMAX. */
#include <limits.h>    /* INT_MAX. */
#include <stdio.h>     /* Stream output, fdopen, fclose, snprintf. */
#include <stdlib.h>    /* malloc, calloc, free. */
#include <string.h>    /* memcpy, memchr, strcmp, strerror. */
#include <sys/stat.h>  /* fstat, struct stat, S_ISREG, S_ISFIFO, S_ISCHR. */
#include <unistd.h>    /* read, write, close, standard descriptors. */
#include <poll.h>      /* poll, pollfd, POLLIN, POLLOUT. */

#ifdef MODULE_FS_TOOL
#include "fs_tool_io.h" /* Bounded typed package capability. */

/* Purpose: Apply the typed workspace operation without process stdio.
 * Args: resource is borrowed; lines is bounded; out starts empty.
 * Rets: 0 success, -1 resource or I/O failure.
 */
static int cat_fs_run(int resource, size_t lines, aishell_fs_result *out)
{
    (void)lines;
    return fs_tool_read(resource, out);
}

const aishell_fs_tool_v1 cmd_cat_fs_tool = {
    sizeof(aishell_fs_tool_v1), AISHELL_FS_TOOL_V1, &cmd_cat_spec,
    "Read one workspace regular file (4096-byte limit); return base64 bytes.",
    AISHELL_FS_READ, cat_fs_run, NULL
};

#endif

enum { HELP, NUMBER, FILES, END, ARG_COUNT };

/* Numbering state belongs to one invocation, across all buffers and files. */
struct copy_state {
    int number;
    int line_start;
    uintmax_t next_line;
    const aishell_stage_v1 *io;
};

/* Purpose: Define the command's options once for parsing and help.
 * Args: table receives owned entries; capacity sizes the file operand list.
 * Rets: 0 on success, 1 if an allocation fails.
 * Notes: Caller frees ARG_COUNT entries, including on failure.
 */
static int build_arguments(void **table, int capacity)
{
    table[HELP] = arg_lit0("h", "help", "Show help and exit.");
    table[NUMBER] = arg_lit0("n", "number", "Number every output line.");
    table[FILES] = arg_filen(NULL, NULL, "FILE", 0, capacity < 3 ? 3 : capacity,
                             "Input files in order; '-' means stdin.");
    table[END] = arg_end(20);
    return arg_nullcheck(table);
}

/* Purpose: Render help using the same argument table used for parsing.
 * Args: out receives help; table contains the command's argument definitions.
 * Rets: void.
 */
static void print_help(FILE *out, void **table)
{
    fputs("Usage: cat", out);
    arg_print_syntax(out, table, "\n\n");
    arg_print_glossary(out, table, "  %-20s %s\n");
    fputs("\nNo files: read stdin. Use -- before dash-prefixed filenames.\n"
          "Exit status: 0 success, 1 I/O failure, 2 argument error.\n",
          out);
}

/* Purpose: Report a system error without contaminating file output.
 * Args: name identifies the failing input or output; error is saved errno.
 * Rets: void.
 */
static void report_error(const aishell_stage_v1 *io, const char *name,
                         int error)
{
    dprintf(io->error, "cat: %s: %s\n", name, strerror(error));
}

/* Purpose: Wait for readiness or cooperative cancellation.
 * Args: io is borrowed; fd/events select the I/O operation. Rets: 0 or -1.
 * Notes: Legacy invocations keep their blocking descriptor semantics.
 */
static int wait_ready(const aishell_stage_v1 *io, int fd, short events)
{
    if (!io->cancelled)
        return 0;
    struct pollfd fds[] = {{fd, events, 0}, {io->cancel_fd, POLLIN, 0}};
    for (;;) {
        if (io->cancelled(io->context)) {
            errno = ECANCELED;
            return -1;
        }
        int result = poll(fds, 2, -1);
        if (io->cancelled(io->context) || fds[1].revents) {
            errno = ECANCELED;
            return -1;
        }
        if (result > 0)
            return 0;
        if (result < 0 && errno != EINTR)
            return -1;
    }
}

/* Purpose: Write every byte, recovering from short writes and interruptions.
 * Args: data supplies size bytes to copy to the borrowed stdout descriptor.
 * Rets: 0 on success; -1 with errno set on failure.
 */
static int write_all(const aishell_stage_v1 *io, const unsigned char *data,
                     size_t size)
{
    while (size > 0) {
        if (wait_ready(io, io->output, POLLOUT))
            return -1;
        ssize_t written = write(io->output, data, size);
        if (written < 0) {
            if (errno == EINTR || (io->cancelled && errno == EAGAIN))
                continue;
            return -1;
        }
        if (written == 0) {
            errno = EIO;
            return -1;
        }
        data += (size_t)written;
        size -= (size_t)written;
    }
    return 0;
}

/* Purpose: Write a buffer, optionally prefixing the start of each line.
 * Args: data supplies size bytes; state tracks numbering across file bounds.
 * Rets: 0 on success; -1 with errno set on output or number overflow failure.
 */
static int write_buffer(const unsigned char *data, size_t size,
                        struct copy_state *state)
{
    if (!state->number)
        return write_all(state->io, data, size);
    while (size > 0) {
        if (state->line_start) {
            char prefix[3 * sizeof(uintmax_t) + 3];
            if (state->next_line == 0) {
                errno = EOVERFLOW;
                return -1;
            }
            int length = snprintf(prefix, sizeof(prefix), "%6" PRIuMAX "\t",
                                  state->next_line);
            if (length < 0 || (size_t)length >= sizeof(prefix)) {
                errno = EOVERFLOW;
                return -1;
            }
            if (write_all(state->io, (const unsigned char *)prefix,
                          (size_t)length) != 0)
                return -1;
            ++state->next_line;
            state->line_start = 0;
        }
        const unsigned char *newline = memchr(data, '\n', size);
        size_t length = newline == NULL ? size : (size_t)(newline - data) + 1;
        if (write_all(state->io, data, length) != 0)
            return -1;
        state->line_start = newline != NULL;
        data += length;
        size -= length;
    }
    return 0;
}

/* Purpose: Copy an input descriptor with optional output line numbering.
 * Args: input is borrowed; state persists across buffers and operands.
 * Rets: 0 on EOF; 1 on read failure; 2 on write failure, preserving errno.
 * Notes: These helper results distinguish failure sources, not exit statuses.
 */
static int copy_input(int input, struct copy_state *state)
{
    unsigned char buffer[8192];
    for (;;) {
        if (wait_ready(state->io, input, POLLIN))
            return 1;
        ssize_t count = read(input, buffer, sizeof(buffer));
        if (count < 0) {
            if (errno == EINTR || (state->io->cancelled && errno == EAGAIN))
                continue;
            return 1;
        }
        if (count == 0)
            return 0;
        if (write_buffer(buffer, (size_t)count, state) != 0)
            return 2;
    }
}

/* Purpose: Copy one operand while retaining ownership of inherited streams.
 * Args: path is a file or '-' for stdin; state belongs to this invocation.
 * Rets: 0 on success, 1 on input failure, 2 on output failure.
 */
static int copy_operand(const char *path, struct copy_state *state)
{
    int borrowed = strcmp(path, "-") == 0;
    const aishell_stage_v1 *io = state->io;
    int input = io->input;
    if (!borrowed) {
        do {
            input = open(path, O_RDONLY | O_CLOEXEC |
                                   (io->cancelled ? O_NONBLOCK : 0));
        } while (input < 0 && errno == EINTR);
    }
    if (input < 0) {
        report_error(io, path, errno);
        return 1;
    }
    struct stat input_info;
    struct stat output_info;
    int result;
    if (fstat(input, &input_info) != 0) {
        result = 1;
    } else if (fstat(io->output, &output_info) != 0) {
        result = 2;
    } else if (S_ISREG(input_info.st_mode) && S_ISREG(output_info.st_mode) &&
               input_info.st_dev == output_info.st_dev &&
               input_info.st_ino == output_info.st_ino) {
        /* Reject aliases too, avoiding corruption or endless append loops. */
        errno = EINVAL;
        result = 1;
    } else {
        result = copy_input(input, state);
    }
    if (result != 0) {
        report_error(io, result == 2 ? "standard output" : path, errno);
    }
    /* On Linux a failed close must not be retried on a reused descriptor. */
    if (!borrowed && close(input) < 0) {
        report_error(io, path, errno);
        if (result == 0)
            result = 1;
    }
    return result;
}

typedef struct {
    void *table[ARG_COUNT];
    char **arguments;
    char *help;
    size_t help_size;
} cat_plan;

/* Purpose: Release parser storage on the main thread after all joins.
 * Args: data owns one prepared invocation. Rets: void.
 */
static void cat_destroy(void *data)
{
    cat_plan *plan = data;
    arg_freetable(plan->table, ARG_COUNT);
    free(plan->arguments);
    free(plan->help);
    free(plan);
}

/* Purpose: Report parse errors without waiting for a pipe or terminal.
 * Args: end contains the errors; worker selects the preparation path.
 * Rets: void. Notes: Best effort for worker preparation. A private pipe
 * reader prevents SIGPIPE if the original reader closes during the write.
 */
static void parse_errors(struct arg_end *end, int worker)
{
    if (!worker) {
        arg_print_errors(stderr, end, "cat");
        return;
    }
    /* Reopening through procfs must not grant write access to stderr. */
    int flags = fcntl(STDERR_FILENO, F_GETFL);
    if (flags < 0)
        return;
    int mode = flags & O_ACCMODE;
    if (mode != O_WRONLY && mode != O_RDWR)
        return;
    struct stat info;
    if (fstat(STDERR_FILENO, &info))
        return;
    if (!S_ISFIFO(info.st_mode) && !S_ISCHR(info.st_mode))
        return;
    int access = S_ISFIFO(info.st_mode) ? O_RDWR : O_WRONLY;
    int fd = open("/proc/self/fd/2",
                  access | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
    if (fd < 0)
        return;
    FILE *out = fdopen(fd, "w");
    if (!out) {
        close(fd);
        return;
    }
    arg_print_errors(out, end, "cat");
    fclose(out);
}

/* Purpose: Parse only on the main thread; do not serialize streaming work.
 * Args: Borrow argc/argv until destroy; result gets state; worker limits I/O.
 * Rets: 0 prepared, 1 resource failure, 2 invalid arguments.
 * Notes: Argtable uses getopt globals. No worker calls Argtable or getopt.
 * Preparation may emit diagnostics, but never file or pipeline output.
 */
static int cat_prepare(int argc, char **argv, void **result, int worker)
{
    *result = NULL;
    if (argc < 1 || argv == NULL) {
        if (!worker)
            fputs("cat: invalid invocation\n", stderr);
        return 2;
    }
    cat_plan *plan = calloc(1, sizeof(*plan));
    if (plan == NULL)
        return 1;
    int status = 1;
    int json = argc == 2 && !strcmp(argv[1], "--help-json");
    int markdown = argc == 2 && !strcmp(argv[1], "--help-md");
    if (json || markdown) {
        FILE *out = open_memstream(&plan->help, &plan->help_size);
        if (out == NULL)
            goto fail;
        int error = json ? cmd_metadata_write(out, &cmd_cat_spec)
                         : cmd_metadata_write_markdown(out, &cmd_cat_spec);
        if (fclose(out) || error)
            goto fail;
    } else {
        plan->arguments = malloc(((size_t)argc + 1) * sizeof(char *));
        if (plan->arguments == NULL || build_arguments(plan->table, argc))
            goto fail;
        memcpy(plan->arguments, argv, (size_t)argc * sizeof(char *));
        plan->arguments[argc] = NULL;
        if (arg_parse(argc, plan->arguments, plan->table)) {
            parse_errors(plan->table[END], worker);
            status = 2;
            goto fail;
        }
        if (((struct arg_lit *)plan->table[HELP])->count) {
            FILE *out = open_memstream(&plan->help, &plan->help_size);
            if (out == NULL)
                goto fail;
            print_help(out, plan->table);
            if (fclose(out))
                goto fail;
        }
    }
    *result = plan;
    return 0;
fail:
    cat_destroy(plan);
    return status;
}

/* Purpose: Concatenate prepared operands using only stage descriptors.
 * Args: data borrows parser storage; io borrows streams and cancellation.
 * Rets: 0 success, 1 I/O/cancellation failure.
 */
static int cat_worker_run(void *data, const aishell_stage_v1 *io)
{
    cat_plan *plan = data;
    if (plan->help)
        return write_all(io, (const unsigned char *)plan->help, plan->help_size)
                   ? 1
                   : 0;
    struct arg_file *files = plan->table[FILES];
    struct copy_state state = {
        .number = ((struct arg_lit *)plan->table[NUMBER])->count > 0,
        .line_start = 1,
        .next_line = 1,
        .io = io};
    int status = 0;
    int count = files->count == 0 ? 1 : files->count;
    for (int i = 0; i < count; ++i) {
        if (io->cancelled && io->cancelled(io->context))
            return 1;
        const char *path = files->count == 0 ? "-" : files->filename[i];
        int result = copy_operand(path, &state);
        if (result != 0)
            status = 1;
        if (result == 2)
            break;
    }
    return status;
}

/* Purpose: Prepare a worker without using blocking process stderr.
 * Args: argc/argv are borrowed; result receives state on success.
 * Rets: cat preparation status.
 */
static int cat_worker_prepare(int argc, char **argv, void **result)
{
    return cat_prepare(argc, argv, result, 1);
}

const aishell_worker_v1 cmd_cat_worker = {
    sizeof(aishell_worker_v1), "cat", cat_worker_prepare, cat_worker_run,
    cat_destroy};

/* Purpose: Retain the sequential legacy ABI and share the descriptor core.
 * Args: argc/argv borrow invocation arguments. Rets: command status.
 */
static int cat_run(int argc, char **argv)
{
    void *plan = NULL;
    int status = cat_prepare(argc, argv, &plan, 0);
    if (status)
        return status;
    const aishell_stage_v1 io = {
        sizeof(io), AISHELL_EXECUTION_V1, 0, 1, 2, -1, NULL, NULL};
    status = cat_worker_run(plan, &io);
    cat_destroy(plan);
    return status;
}

/* Purpose: Provide the command-specification help entry point.
 * Args: out is the caller's output stream.
 * Rets: void.
 */
static void cat_print_usage(FILE *out)
{
    void *table[ARG_COUNT] = {0};
    if (build_arguments(table, 3) == 0) {
        print_help(out, table);
    } else {
        fputs("cat: cannot allocate argument table\n", stderr);
    }
    arg_freetable(table, ARG_COUNT);
}

/* Purpose: Describe file operands without the parser's storage limit.
 * Args: visit borrows the table; context is passed unchanged.
 * Rets: 0 on success, -1 on failure.
 */
static int cat_metadata(cmd_metadata_visitor visit, void *context)
{
    if (visit == NULL)
        return -1;
    void *table[ARG_COUNT] = {0};
    int status = -1;
    if (build_arguments(table, 3) == 0) {
        ((struct arg_file *)table[FILES])->hdr.maxcount = INT_MAX;
        if (visit(table, context) == 0)
            status = 0;
    }
    arg_freetable(table, ARG_COUNT);
    return status;
}

cmd_spec_t cmd_cat_spec = {
    .name = "cat",
    .summary = "Concatenate files to standard output.",
    .long_help = "Copy files in operand order; optionally number output lines.",
    .run = cat_run,
    .print_usage = cat_print_usage,
    .visit_metadata = cat_metadata};
