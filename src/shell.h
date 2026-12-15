#ifndef SHELL_H
#define SHELL_H
#include <stddef.h> /* size_t. */

/* Requires argc > 0, argv with argc non-NULL strings and a NULL terminator,
 * non-NULL stop, and initialized builtin registry. Arguments are borrowed.
 */
int shell_dispatch(int argc, char **argv, int *stop, int previous_status);
int shell_loop(void);
int shell_loop_bounded(size_t limit);
int shell_loop_wait(size_t limit, int (*wait_input)(void));
int shell_loop_propose(size_t limit, int (*wait_input)(void),
                       int (*propose)(char *, int *));
int shell_confirm_proposal(const char *proposal, const char *description);
void shell_enable_control(int (*control)(int, char **));
void shell_enable_execution(int (*command)(int, char **, int *),
                            int (*line)(char *, int *, int));
extern int (*shell_line_executor)(char *, int *, int);
int shell_help(void);
int shell_commands_json(void);
#endif
