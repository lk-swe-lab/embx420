/* Summary: Declare bounded typed-provider I/O.
 * Purpose: Reuse byte acquisition without legacy process stdio.
 */
#ifndef FS_TOOL_IO_H
#define FS_TOOL_IO_H
#include "fs_tool_abi.h" /* Byte limits and result ownership. */
/* Read a single-link regular file, at most 4096 bytes plus one excess probe.
 * Borrow fd, use pread, and return no usable result after failure.
 * Regular-file kernel I/O cannot have a strict wall-clock deadline here.
 */
int fs_tool_read(int fd, aishell_fs_result *out);
#endif
