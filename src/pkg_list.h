#ifndef PKG_LIST_H
#define PKG_LIST_H
#include <stddef.h> /* size_t. */
#include <stdio.h>  /* FILE. */

typedef enum { PKG_LIST_EMPTY = 1 } pkg_list_request;
typedef enum { PKG_RETAINED, PKG_ACTIVE } pkg_selection;

typedef struct {
    const char *name;
    const char *version;
    pkg_selection selection;
} pkg_list_row;

/* Rows and strings are borrowed only during the call. A nonzero result
 * stops the scan. A sink must not reenter the store or call a transport. */
typedef int (*pkg_list_sink)(const pkg_list_row *, void *);
typedef int (*pkg_list_provider)(void *, pkg_list_request, pkg_list_sink,
                                 void *, FILE *);

enum { PKG_LIST_OK, PKG_LIST_FAILED, PKG_LIST_INVALID, PKG_LIST_LIMIT };
extern const char pkg_list_verb[];
extern const char pkg_list_usage[];

int pkg_list_normalize(size_t fields, pkg_list_request *request);
int pkg_list_run(void *provider, pkg_list_request request, pkg_list_sink sink,
                 void *context, FILE *errors);
const char *pkg_selection_text(pkg_selection selection);

typedef enum { PKG_LIST_MD, PKG_LIST_JSON, PKG_LIST_SCHEMA } pkg_list_format;
int pkg_list_write_doc(FILE *out, pkg_list_format format);
#endif
