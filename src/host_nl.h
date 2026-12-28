/* Summary: Define the optional laptop proposal hook.
 * Purpose: Keep local confirmation outside the parser and MCP transport.
 */
#ifndef HOST_NL_H
#define HOST_NL_H
#include <features.h> /* __GLIBC_PREREQ. */
#if defined(__linux__) && defined(__GLIBC_PREREQ) && !defined(AISHELL_NO_NL)
#if __GLIBC_PREREQ(2, 34)
#define AISHELL_HAS_NL 1
int host_nl_input(char *query, int *status);
#endif
#endif
#endif
