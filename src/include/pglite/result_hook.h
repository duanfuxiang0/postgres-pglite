#ifndef PGLITE_RESULT_HOOK_H
#define PGLITE_RESULT_HOOK_H

#include <stdint.h>

typedef struct PgliteResultField {
    const char *name;
    uint32_t table_oid;
    int32_t column_attno;
    uint32_t type_oid;
    int16_t type_len;
    int32_t type_mod;
    int16_t format_code;
} PgliteResultField;

typedef struct PgliteProtoHook {
    void (*on_row_description)(void *arg, int field_count, const PgliteResultField *fields);
    void (*on_data_row)(void *arg, int field_count, const char *const *values,
                        const int *lengths, const int16_t *formats);
    void (*on_command_complete)(void *arg, const char *command_tag);
    void (*on_error_message)(void *arg, const char *message);
    void *arg;
} PgliteProtoHook;

int  pglite_proto_install_hook(PgliteProtoHook *hook);
void pglite_proto_clear_hook(PgliteProtoHook *hook);
int  pglite_proto_hook_active(void);

void pglite_proto_emit_row_description(int field_count, const PgliteResultField *fields);
void pglite_proto_emit_data_row(int field_count, const char *const *values,
                                const int *lengths, const int16_t *formats);
void pglite_proto_emit_command_complete(const char *command_tag);
void pglite_proto_emit_error(const char *message);

#endif /* PGLITE_RESULT_HOOK_H */


