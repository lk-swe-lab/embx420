#ifndef CMD_METADATA_H
#define CMD_METADATA_H

#include "cmd_spec.h" /* cmd_spec_t, FILE. */

/* Write one command object as JSON. Streams/specs are borrowed.
 * Return 0 after flush, -1 for missing metadata or allocation/output error.
 * Failure can leave partial bytes; callers must use private staging output.
 */
int cmd_metadata_write(FILE *out, const cmd_spec_t *spec);

/* Write Markdown for a structured command. Return 0 on success, -1 on error. */
int cmd_metadata_write_markdown(FILE *out, const cmd_spec_t *spec);

/* Render a sole, exact help export flag. Return -1 if not handled. */
int cmd_help_export(const cmd_spec_t *spec, int argc, char **argv);

#endif
