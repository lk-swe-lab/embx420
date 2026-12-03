/* Purpose: Define the private, bounded MCP package upload service. */
#ifndef HOST_UPLOAD_H
#define HOST_UPLOAD_H
#include <stdint.h> /* int64_t. */
#include "pkg_json.h" /* pj_value. */
#include "pkg_native.h" /* pkg_native_release. */

typedef struct {
    int directory;
    unsigned char digest[32];
} host_upload_policy;

typedef struct host_upload host_upload;

typedef struct {
    const char *status;
    int committed;
    char id[33];
    pkg_native_release release;
} host_upload_result;

enum { UPLOAD_BEGIN, UPLOAD_CHUNK, UPLOAD_FINISH, UPLOAD_ABORT, UPLOAD_INSTALL,
       UPLOAD_TOOL_COUNT };
extern const char *const host_upload_names[UPLOAD_TOOL_COUNT];
extern const char *const host_upload_docs[UPLOAD_TOOL_COUNT];

/* A policy exists only for an explicitly approved admin listener. */
int host_upload_policy_read(host_upload_policy *policy, int directory);
int host_upload_clear(host_upload **slot);
int64_t host_upload_deadline(const host_upload *upload);
host_upload_result host_upload_call(const host_upload_policy *policy,
                                    host_upload **slot, size_t operation,
                                    const pj_value *args);
#endif
