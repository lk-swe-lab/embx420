#ifndef MCP_TEXT_ABI_H
#define MCP_TEXT_ABI_H
#include "cmd_spec.h" /* cmd_spec_t. */
#include <stddef.h>   /* size_t. */
#include <stdio.h>    /* FILE. */

#define AISHELL_TEXT_TOOL_ENTRY "aishell_text_tool_entry_v1"
#define AISHELL_TEXT_TOOL_V1 1u

/* Visit one optional string input. Strings are borrowed for this visit. */
typedef int (*aishell_text_field_visitor)(const char *name, const char *summary,
                                          const char *fallback, void *context);

typedef struct {
    size_t size;
    unsigned int version;
    const cmd_spec_t *command;
    int (*describe)(aishell_text_field_visitor visit, void *context);
    /* NULL value selects the default. Output is borrowed. 0 means success. */
    int (*render)(FILE *output, const char *value);
} aishell_text_tool_v1;

typedef const aishell_text_tool_v1 *(*aishell_text_tool_entry_fn)(void);
#endif
