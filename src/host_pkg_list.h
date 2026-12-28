/* Summary: Declare the package list functions and result type.
 * Purpose: Define how callers collect and release rows without parsing text.
 */

#ifndef HOST_PKG_LIST_H
#define HOST_PKG_LIST_H
#include "pkg_json.h" /* Decoded input tree. */
#include "pkg_list.h" /* Typed list rows and status. */

typedef struct {
    pkg_list_row *rows;
    size_t count;
} pkg_list_result;

/* Call enable before loading modules. Collection borrows decoded input
 * (NULL means omitted). out must be empty. On failure it stays empty.
 * Owned rows are available only after the store closes. */
void host_pkg_list_enable(void);
int host_pkg_list_collect(const pj_value *input, pkg_list_result *out);
/* Uses the existing lock only. Work limits do not interrupt filesystem I/O. */
int host_pkg_list_collect_bounded(const pj_value *input, pkg_list_result *out);
void pkg_list_result_free(pkg_list_result *result);
#endif
