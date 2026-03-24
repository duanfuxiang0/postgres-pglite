#include "postgres.h"

#include "pglite/result_hook.h"

#ifdef PGLITE_NATIVE_BUILD
static PgliteProtoHook *volatile current_hook = NULL;
#endif

int
pglite_proto_install_hook(PgliteProtoHook *hook)
{
#ifdef PGLITE_NATIVE_BUILD
    if (hook == NULL)
        return 0;

    /*
     * v1 only supports one active hook at a time; reject re-entrant install
     * instead of silently replacing the existing hook.
     */
    if (current_hook != NULL)
        return 0;

    current_hook = hook;
    return 1;
#else
    (void) hook;
    return 0;
#endif
}

void
pglite_proto_clear_hook(PgliteProtoHook *hook)
{
#ifdef PGLITE_NATIVE_BUILD
    if (current_hook == hook)
        current_hook = NULL;
#else
    (void) hook;
#endif
}

int
pglite_proto_hook_active(void)
{
#ifdef PGLITE_NATIVE_BUILD
    return current_hook != NULL;
#else
    return 0;
#endif
}

void
pglite_proto_emit_row_description(int field_count, const PgliteResultField *fields)
{
#ifdef PGLITE_NATIVE_BUILD
    PgliteProtoHook *hook = current_hook;
    if (hook && hook->on_row_description)
        hook->on_row_description(hook->arg, field_count, fields);
#else
    (void) field_count;
    (void) fields;
#endif
}

void
pglite_proto_emit_data_row(int field_count, const char *const *values,
                           const int *lengths, const int16_t *formats)
{
#ifdef PGLITE_NATIVE_BUILD
    PgliteProtoHook *hook = current_hook;
    if (hook && hook->on_data_row)
        hook->on_data_row(hook->arg, field_count, values, lengths, formats);
#else
    (void) field_count;
    (void) values;
    (void) lengths;
    (void) formats;
#endif
}

void
pglite_proto_emit_command_complete(const char *command_tag)
{
#ifdef PGLITE_NATIVE_BUILD
    PgliteProtoHook *hook = current_hook;
    if (hook && hook->on_command_complete)
        hook->on_command_complete(hook->arg, command_tag);
#else
    (void) command_tag;
#endif
}

void
pglite_proto_emit_error(const char *message)
{
#ifdef PGLITE_NATIVE_BUILD
    PgliteProtoHook *hook = current_hook;
    if (hook && hook->on_error_message)
        hook->on_error_message(hook->arg, message);
#else
    (void) message;
#endif
}

