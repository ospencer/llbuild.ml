#include "llbuild_runtime.h"

#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/wait.h>
#endif

#ifdef _WIN32
#define process_identifier(pid) ((intnat)(intptr_t)(pid))
#else
#define process_identifier(pid) ((intnat)(pid))
extern char **environ;
#endif

enum {
  DELEGATE_FILE_SYSTEM,
  DELEGATE_LOOKUP_TOOL,
  DELEGATE_HANDLE_DIAGNOSTIC,
  DELEGATE_HAD_COMMAND_FAILURE,
  DELEGATE_COMMAND_STATUS_CHANGED,
  DELEGATE_COMMAND_PREPARING,
  DELEGATE_SHOULD_COMMAND_START,
  DELEGATE_COMMAND_STARTED,
  DELEGATE_COMMAND_FINISHED,
  DELEGATE_COMMAND_FOUND_DISCOVERED_DEPENDENCY,
  DELEGATE_COMMAND_HAD_ERROR,
  DELEGATE_COMMAND_HAD_NOTE,
  DELEGATE_COMMAND_HAD_WARNING,
  DELEGATE_COMMAND_CANNOT_BUILD_OUTPUT_DUE_TO_MISSING_INPUTS,
  DELEGATE_CHOOSE_COMMAND_FROM_MULTIPLE_PRODUCERS,
  DELEGATE_CANNOT_BUILD_NODE_DUE_TO_MULTIPLE_PRODUCERS,
  DELEGATE_COMMAND_PROCESS_STARTED,
  DELEGATE_COMMAND_PROCESS_HAD_ERROR,
  DELEGATE_COMMAND_PROCESS_HAD_OUTPUT,
  DELEGATE_COMMAND_PROCESS_FINISHED,
  DELEGATE_DETERMINED_RULE_NEEDS_TO_RUN,
  DELEGATE_CYCLE_DETECTED,
  DELEGATE_SHOULD_RESOLVE_CYCLE,
};

enum {
  FILE_SYSTEM_CREATE_DIRECTORY,
  FILE_SYSTEM_GET_FILE_CONTENTS,
  FILE_SYSTEM_REMOVE,
  FILE_SYSTEM_GET_FILE_INFO,
  FILE_SYSTEM_GET_LINK_INFO,
  FILE_SYSTEM_CREATE_SYMLINK,
};

enum { TOOL_CREATE_COMMAND, TOOL_CREATE_CUSTOM_COMMAND };

enum {
  COMMAND_ATTRIBUTES,
  COMMAND_SIGNATURE,
  COMMAND_START,
  COMMAND_PROVIDE_VALUE,
  COMMAND_EXECUTION,
  COMMAND_IS_RESULT_VALID,
};

enum { EXECUTION_BLOCKING, EXECUTION_DETACHED };
enum { DETACHED_START, DETACHED_CANCEL };
enum { ATTRIBUTE_STRING, ATTRIBUTE_LIST, ATTRIBUTE_MAP };

enum {
  INVOCATION_BUILD_FILE,
  INVOCATION_DATABASE_PATH,
  INVOCATION_TRACE_FILE_PATH,
  INVOCATION_ENVIRONMENT,
  INVOCATION_SHOW_VERBOSE_STATUS,
  INVOCATION_SERIAL,
  INVOCATION_SCHEDULER_ALGORITHM,
  INVOCATION_SCHEDULER_LANES,
  INVOCATION_QUALITY_OF_SERVICE,
};

enum {
  SPAWN_ENVIRONMENT,
  SPAWN_WORKING_DIRECTORY,
  SPAWN_CAN_SAFELY_INTERRUPT,
  SPAWN_ON_STARTED,
  SPAWN_ON_ERROR,
  SPAWN_ON_OUTPUT,
};

typedef struct build_system {
  owner owner;
  llb_buildsystem_t *handle;
  value delegate;
  value populate_description;
  c_string_array environment;
  atomic_bool building;
} build_system;

typedef struct {
  build_system *system;
  value tool;
} tool_context;

typedef struct {
  build_system *system;
  value command;
  llb_buildsystem_command_t *handle;
} command_context;

/*
 * The state behind a Command_interface.t, shared with the Completion.t of a
 * detached command. It outlives the callback that created it for as long as
 * OCaml holds either value, but only answers while valid is set.
 */
typedef struct {
  build_system *system;
  llb_task_interface_t task_interface;
  llb_buildsystem_interface_t *build_interface;
  llb_buildsystem_queue_job_context_t *job_context;
  void *result_context;
  void (*result_function)(void *, llb_buildsystem_command_result_t,
                          llb_build_value *);
  atomic_bool valid;
  atomic_bool completed;
  atomic_int references;
} command_interface;

static _Thread_local llb_buildsystem_command_result_t pending_command_result =
    llb_buildsystem_command_result_failed;

static void system_cancel(owner *owner) {
  build_system *system = (build_system *)owner;
  llb_buildsystem_cancel(system->handle);
}

static bool invoke(owner *owner, value closure, int argument_count,
                   value *arguments, value *result_out) {
  value result = caml_callbackN_exn(closure, argument_count, arguments);
  if (Is_exception_result(result)) {
    llbuild_owner_record_failure(owner, Extract_exception(result));
    return false;
  }
  if (result_out != NULL)
    *result_out = result;
  return true;
}

static value delegate_field(build_system *system, int field) {
  return Field(system->delegate, field);
}

static value command_value(llb_buildsystem_command_t *command) {
  return caml_copy_nativeint((intnat)command);
}

static llb_buildsystem_command_t *command_of_value(value command) {
  return (llb_buildsystem_command_t *)Nativeint_val(command);
}

static value ocaml_command_list(llb_buildsystem_command_t **commands,
                               uint64_t count) {
  CAMLparam0();
  CAMLlocal3(list, cell, command);
  list = Val_emptylist;
  for (uint64_t index = count; index > 0; index--) {
    command = command_value(commands[index - 1]);
    cell = caml_alloc_small(2, 0);
    Field(cell, 0) = command;
    Field(cell, 1) = list;
    list = cell;
  }
  CAMLreturn(list);
}

enum { EXIT_STATUS_EXITED, EXIT_STATUS_SIGNALED };

static value ocaml_exit_status(int status, bool started) {
  if (!started || status == -1)
    return Val_int(0);
#ifdef _WIN32
  return llbuild_ocaml_tagged(EXIT_STATUS_EXITED, Val_int(status));
#else
  if (WIFSIGNALED(status))
    return llbuild_ocaml_tagged(EXIT_STATUS_SIGNALED, Val_int(WTERMSIG(status)));
  return llbuild_ocaml_tagged(EXIT_STATUS_EXITED, Val_int(WEXITSTATUS(status)));
#endif
}

static value ocaml_process_result(
    const llb_buildsystem_command_extended_result_t *result) {
  CAMLparam0();
  CAMLlocal3(record, pid, exit_status);
  intnat identifier = process_identifier(result->pid);
  pid = identifier == -1 ? Val_none : llbuild_ocaml_option_some(Val_long(identifier));
  exit_status = ocaml_exit_status(result->exit_status, identifier != -1);
  record = caml_alloc_tuple(6);
  Store_field(record, 0, Val_int(result->result));
  Store_field(record, 1, exit_status);
  Store_field(record, 2, Val_long(result->utime));
  Store_field(record, 3, Val_long(result->stime));
  Store_field(record, 4, Val_long(result->maxrss));
  Store_field(record, 5, pid);
  CAMLreturn(record);
}

/* Notifications: calls whose result is ignored */

typedef enum {
  ARGUMENT_COMMAND,
  ARGUMENT_INT,
  ARGUMENT_DATA,
  ARGUMENT_STRING,
  ARGUMENT_PROCESS,
  ARGUMENT_PROCESS_RESULT,
} argument_kind;

typedef struct {
  argument_kind kind;
  union {
    llb_buildsystem_command_t *command;
    intnat number;
    const llb_data_t *data;
    const char *string;
    const llb_buildsystem_command_extended_result_t *process_result;
  };
} argument;

static value argument_value(argument argument) {
  switch (argument.kind) {
  case ARGUMENT_COMMAND:
    return command_value(argument.command);
  case ARGUMENT_INT:
  case ARGUMENT_PROCESS:
    return Val_long(argument.number);
  case ARGUMENT_DATA:
    return llbuild_ocaml_string_of_data(argument.data);
  case ARGUMENT_STRING:
    return caml_copy_string(argument.string);
  case ARGUMENT_PROCESS_RESULT:
    return ocaml_process_result(argument.process_result);
  }
  return Val_unit;
}

static void notify_in_runtime(build_system *system, int field,
                              int argument_count, argument *arguments) {
  CAMLparam0();
  CAMLlocalN(values, 4);
  for (int index = 0; index < argument_count; index++)
    values[index] = argument_value(arguments[index]);
  invoke(&system->owner, delegate_field(system, field), argument_count, values,
         NULL);
  CAMLreturn0;
}

static void notify(build_system *system, int field, int argument_count,
                   argument *arguments) {
  if (llbuild_owner_has_failed(&system->owner))
    return;
  callback_entry entry = llbuild_enter_callback();
  notify_in_runtime(system, field, argument_count, arguments);
  llbuild_leave_callback(&system->owner, entry);
}

static argument command_argument(llb_buildsystem_command_t *command) {
  return (argument){.kind = ARGUMENT_COMMAND, .command = command};
}

static argument int_argument(intnat number) {
  return (argument){.kind = ARGUMENT_INT, .number = number};
}

static argument data_argument(const llb_data_t *data) {
  return (argument){.kind = ARGUMENT_DATA, .data = data};
}

static argument string_argument(const char *string) {
  return (argument){.kind = ARGUMENT_STRING, .string = string};
}

static argument process_argument(llb_buildsystem_process_t *process) {
  return (argument){.kind = ARGUMENT_PROCESS,
                    .number = (intnat)(uintptr_t)process};
}

static argument process_result_argument(
    const llb_buildsystem_command_extended_result_t *result) {
  return (argument){.kind = ARGUMENT_PROCESS_RESULT, .process_result = result};
}

static void command_status_changed(void *context,
                                   llb_buildsystem_command_t *command,
                                   llb_buildsystem_command_status_kind_t kind) {
  argument arguments[] = {command_argument(command), int_argument(kind)};
  notify(context, DELEGATE_COMMAND_STATUS_CHANGED, 2, arguments);
}

static void command_preparing(void *context,
                              llb_buildsystem_command_t *command) {
  argument arguments[] = {command_argument(command)};
  notify(context, DELEGATE_COMMAND_PREPARING, 1, arguments);
}

static void command_started(void *context, llb_buildsystem_command_t *command) {
  argument arguments[] = {command_argument(command)};
  notify(context, DELEGATE_COMMAND_STARTED, 1, arguments);
}

static void command_finished(void *context, llb_buildsystem_command_t *command,
                             llb_buildsystem_command_result_t result) {
  argument arguments[] = {command_argument(command), int_argument(result)};
  notify(context, DELEGATE_COMMAND_FINISHED, 2, arguments);
}

static void command_found_discovered_dependency(
    void *context, llb_buildsystem_command_t *command, const char *path,
    llb_buildsystem_discovered_dependency_kind_t kind) {
  argument arguments[] = {command_argument(command), string_argument(path), int_argument(kind)};
  notify(context, DELEGATE_COMMAND_FOUND_DISCOVERED_DEPENDENCY, 3, arguments);
}

static void command_had_error(void *context, llb_buildsystem_command_t *command,
                              const llb_data_t *data) {
  argument arguments[] = {command_argument(command), data_argument(data)};
  notify(context, DELEGATE_COMMAND_HAD_ERROR, 2, arguments);
}

static void command_had_note(void *context, llb_buildsystem_command_t *command,
                             const llb_data_t *data) {
  argument arguments[] = {command_argument(command), data_argument(data)};
  notify(context, DELEGATE_COMMAND_HAD_NOTE, 2, arguments);
}

static void command_had_warning(void *context,
                                llb_buildsystem_command_t *command,
                                const llb_data_t *data) {
  argument arguments[] = {command_argument(command), data_argument(data)};
  notify(context, DELEGATE_COMMAND_HAD_WARNING, 2, arguments);
}

static void command_process_started(void *context,
                                    llb_buildsystem_command_t *command,
                                    llb_buildsystem_process_t *process) {
  argument arguments[] = {command_argument(command), process_argument(process)};
  notify(context, DELEGATE_COMMAND_PROCESS_STARTED, 2, arguments);
}

static void command_process_had_error(void *context,
                                      llb_buildsystem_command_t *command,
                                      llb_buildsystem_process_t *process,
                                      const llb_data_t *data) {
  argument arguments[] = {command_argument(command), process_argument(process), data_argument(data)};
  notify(context, DELEGATE_COMMAND_PROCESS_HAD_ERROR, 3, arguments);
}

static void command_process_had_output(void *context,
                                       llb_buildsystem_command_t *command,
                                       llb_buildsystem_process_t *process,
                                       const llb_data_t *data) {
  argument arguments[] = {command_argument(command), process_argument(process), data_argument(data)};
  notify(context, DELEGATE_COMMAND_PROCESS_HAD_OUTPUT, 3, arguments);
}

static void command_process_finished(
    void *context, llb_buildsystem_command_t *command,
    llb_buildsystem_process_t *process,
    const llb_buildsystem_command_extended_result_t *result) {
  argument arguments[] = {command_argument(command), process_argument(process),
                          process_result_argument(result)};
  notify(context, DELEGATE_COMMAND_PROCESS_FINISHED, 3, arguments);
}

static void had_command_failure(void *context) {
  build_system *system = context;
  if (llbuild_owner_has_failed(&system->owner))
    return;
  callback_entry entry = llbuild_enter_callback();
  value unit = Val_unit;
  invoke(&system->owner,
         Field(delegate_field(system, DELEGATE_HAD_COMMAND_FAILURE), 0), 1,
         &unit, NULL);
  llbuild_leave_callback(&system->owner, entry);
}

static void handle_diagnostic_in_runtime(build_system *system,
                                         llb_buildsystem_diagnostic_kind_t kind,
                                         const char *filename, int line,
                                         int column, const char *message) {
  CAMLparam0();
  CAMLlocal4(diagnostic, filename_value, message_value, position);
  CAMLlocal1(column_value);
  filename_value = filename == NULL || filename[0] == '\0'
                       ? Val_none
                       : llbuild_ocaml_option_some(caml_copy_string(filename));
  position = line < 0 ? Val_none : llbuild_ocaml_option_some(Val_int(line));
  column_value = column < 0 ? Val_none : llbuild_ocaml_option_some(Val_int(column));
  message_value = caml_copy_string(message);
  diagnostic = caml_alloc_tuple(5);
  Store_field(diagnostic, 0, Val_int(kind));
  Store_field(diagnostic, 1, filename_value);
  Store_field(diagnostic, 2, position);
  Store_field(diagnostic, 3, column_value);
  Store_field(diagnostic, 4, message_value);
  invoke(&system->owner, delegate_field(system, DELEGATE_HANDLE_DIAGNOSTIC), 1,
         &diagnostic, NULL);
  CAMLreturn0;
}

static void handle_diagnostic(void *context,
                              llb_buildsystem_diagnostic_kind_t kind,
                              const char *filename, int line, int column,
                              const char *message) {
  build_system *system = context;
  if (llbuild_owner_has_failed(&system->owner))
    return;
  callback_entry entry = llbuild_enter_callback();
  handle_diagnostic_in_runtime(system, kind, filename, line, column, message);
  llbuild_leave_callback(&system->owner, entry);
}

static bool should_command_start_in_runtime(build_system *system,
                                            llb_buildsystem_command_t *command) {
  CAMLparam0();
  CAMLlocal2(argument, result);
  argument = command_value(command);
  if (!invoke(&system->owner,
              Field(delegate_field(system, DELEGATE_SHOULD_COMMAND_START), 0),
              1, &argument, &result))
    CAMLreturnT(bool, false);
  CAMLreturnT(bool, Bool_val(result));
}

static bool should_command_start(void *context,
                                 llb_buildsystem_command_t *command) {
  build_system *system = context;
  if (llbuild_owner_has_failed(&system->owner))
    return false;
  callback_entry entry = llbuild_enter_callback();
  bool start = should_command_start_in_runtime(system, command);
  llbuild_leave_callback(&system->owner, entry);
  return start;
}

static void missing_inputs_in_runtime(build_system *system,
                                      llb_buildsystem_command_t *command,
                                      llb_build_key_t **output,
                                      llb_build_key_t **inputs,
                                      uint64_t input_count) {
  CAMLparam0();
  CAMLlocalN(arguments, 3);
  arguments[0] = command_value(command);
  arguments[1] = output == NULL || *output == NULL
                     ? Val_none
                     : llbuild_ocaml_option_some(llbuild_ocaml_build_key_of_c(*output));
  arguments[2] = llbuild_ocaml_build_key_list_of_c(inputs, input_count);
  invoke(&system->owner,
         delegate_field(system,
                        DELEGATE_COMMAND_CANNOT_BUILD_OUTPUT_DUE_TO_MISSING_INPUTS),
         3, arguments, NULL);
  CAMLreturn0;
}

static void command_cannot_build_output_due_to_missing_inputs(
    void *context, llb_buildsystem_command_t *command, llb_build_key_t **output,
    llb_build_key_t **inputs, uint64_t input_count) {
  build_system *system = context;
  if (llbuild_owner_has_failed(&system->owner))
    return;
  callback_entry entry = llbuild_enter_callback();
  missing_inputs_in_runtime(system, command, output, inputs, input_count);
  llbuild_leave_callback(&system->owner, entry);
}

static llb_buildsystem_command_t *
multiple_producers_in_runtime(build_system *system, int field, bool choose,
                              llb_build_key_t **output,
                              llb_buildsystem_command_t **commands,
                              uint64_t command_count) {
  CAMLparam0();
  CAMLlocalN(arguments, 2);
  CAMLlocal2(closure, result);
  arguments[0] = llbuild_ocaml_build_key_of_c(*output);
  arguments[1] = ocaml_command_list(commands, command_count);
  closure = delegate_field(system, field);
  if (choose)
    closure = Field(closure, 0);
  if (!invoke(&system->owner, closure, 2, arguments, &result) || !choose ||
      !Is_block(result))
    CAMLreturnT(llb_buildsystem_command_t *, NULL);
  CAMLreturnT(llb_buildsystem_command_t *, command_of_value(Field(result, 0)));
}

static llb_buildsystem_command_t *
choose_command_from_multiple_producers(void *context, llb_build_key_t **output,
                                       llb_buildsystem_command_t **commands,
                                       uint64_t command_count) {
  build_system *system = context;
  if (llbuild_owner_has_failed(&system->owner))
    return NULL;
  callback_entry entry = llbuild_enter_callback();
  llb_buildsystem_command_t *chosen = multiple_producers_in_runtime(
      system, DELEGATE_CHOOSE_COMMAND_FROM_MULTIPLE_PRODUCERS, true, output,
      commands, command_count);
  llbuild_leave_callback(&system->owner, entry);
  return chosen;
}

static void
cannot_build_node_due_to_multiple_producers(void *context,
                                            llb_build_key_t **output,
                                            llb_buildsystem_command_t **commands,
                                            uint64_t command_count) {
  build_system *system = context;
  if (llbuild_owner_has_failed(&system->owner))
    return;
  callback_entry entry = llbuild_enter_callback();
  multiple_producers_in_runtime(
      system, DELEGATE_CANNOT_BUILD_NODE_DUE_TO_MULTIPLE_PRODUCERS, false,
      output, commands, command_count);
  llbuild_leave_callback(&system->owner, entry);
}

static void rule_needs_to_run_in_runtime(build_system *system,
                                         llb_build_key_t *rule,
                                         llb_rule_run_reason_t reason,
                                         llb_build_key_t *input) {
  CAMLparam0();
  CAMLlocalN(arguments, 2);
  CAMLlocal1(input_key);
  arguments[0] = llbuild_ocaml_build_key_of_c(rule);
  switch (reason) {
  case llb_rule_run_reason_never_built:
    arguments[1] = Val_int(0);
    break;
  case llb_rule_run_reason_signature_changed:
    arguments[1] = Val_int(1);
    break;
  case llb_rule_run_reason_input_rebuilt:
    if (input != NULL) {
      input_key = llbuild_ocaml_build_key_of_c(input);
      arguments[1] = caml_alloc_small(1, 0);
      Field(arguments[1], 0) = input_key;
      break;
    }
    arguments[1] = Val_int(2);
    break;
  case llb_rule_run_reason_forced:
    arguments[1] = Val_int(3);
    break;
  default:
    arguments[1] = Val_int(2);
    break;
  }
  invoke(&system->owner,
         delegate_field(system, DELEGATE_DETERMINED_RULE_NEEDS_TO_RUN), 2,
         arguments, NULL);
  CAMLreturn0;
}

static void determined_rule_needs_to_run(void *context,
                                         llb_build_key_t *rule_needing_to_run,
                                         llb_rule_run_reason_t reason,
                                         llb_build_key_t *input_rule) {
  build_system *system = context;
  if (llbuild_owner_has_failed(&system->owner))
    return;
  callback_entry entry = llbuild_enter_callback();
  rule_needs_to_run_in_runtime(system, rule_needing_to_run, reason, input_rule);
  llbuild_leave_callback(&system->owner, entry);
}

static void cycle_detected_in_runtime(build_system *system,
                                      llb_build_key_t **rules,
                                      uint64_t rule_count) {
  CAMLparam0();
  CAMLlocal1(list);
  list = llbuild_ocaml_build_key_list_of_c(rules, rule_count);
  invoke(&system->owner, delegate_field(system, DELEGATE_CYCLE_DETECTED), 1,
         &list, NULL);
  CAMLreturn0;
}

static void cycle_detected(void *context, llb_build_key_t **rules,
                           uint64_t rule_count) {
  build_system *system = context;
  if (llbuild_owner_has_failed(&system->owner))
    return;
  callback_entry entry = llbuild_enter_callback();
  cycle_detected_in_runtime(system, rules, rule_count);
  llbuild_leave_callback(&system->owner, entry);
}

static bool should_resolve_cycle_in_runtime(build_system *system,
                                            llb_build_key_t **rules,
                                            uint64_t rule_count,
                                            llb_build_key_t *candidate,
                                            llb_cycle_action_t action) {
  CAMLparam0();
  CAMLlocalN(arguments, 3);
  CAMLlocal1(result);
  arguments[0] = llbuild_ocaml_build_key_list_of_c(rules, rule_count);
  arguments[1] = llbuild_ocaml_build_key_of_c(candidate);
  arguments[2] = Val_int(action);
  if (!invoke(&system->owner,
              Field(delegate_field(system, DELEGATE_SHOULD_RESOLVE_CYCLE), 0),
              3, arguments, &result))
    CAMLreturnT(bool, false);
  CAMLreturnT(bool, Bool_val(result));
}

static uint8_t should_resolve_cycle(void *context, llb_build_key_t **rules,
                                    uint64_t rule_count,
                                    llb_build_key_t *candidate,
                                    llb_cycle_action_t action) {
  build_system *system = context;
  if (llbuild_owner_has_failed(&system->owner))
    return 0;
  callback_entry entry = llbuild_enter_callback();
  bool resolve = should_resolve_cycle_in_runtime(system, rules, rule_count,
                                                 candidate, action);
  llbuild_leave_callback(&system->owner, entry);
  return resolve;
}

/* File system */

static value file_system_field(build_system *system, int field) {
  return Field(Field(delegate_field(system, DELEGATE_FILE_SYSTEM), 0), field);
}

static bool file_system_predicate_in_runtime(build_system *system, int field,
                                             const char *path,
                                             const char *second_path) {
  CAMLparam0();
  CAMLlocalN(arguments, 2);
  CAMLlocal1(result);
  arguments[0] = caml_copy_string(path);
  if (second_path != NULL)
    arguments[1] = caml_copy_string(second_path);
  if (!invoke(&system->owner, file_system_field(system, field),
              second_path == NULL ? 1 : 2, arguments, &result))
    CAMLreturnT(bool, false);
  CAMLreturnT(bool, Bool_val(result));
}

static bool file_system_predicate(build_system *system, int field,
                                  const char *path, const char *second_path) {
  if (llbuild_owner_has_failed(&system->owner))
    return false;
  callback_entry entry = llbuild_enter_callback();
  bool result =
      file_system_predicate_in_runtime(system, field, path, second_path);
  llbuild_leave_callback(&system->owner, entry);
  return result;
}

static bool fs_create_directory(void *context, const char *path) {
  return file_system_predicate(context, FILE_SYSTEM_CREATE_DIRECTORY, path,
                               NULL);
}

static bool fs_remove(void *context, const char *path) {
  return file_system_predicate(context, FILE_SYSTEM_REMOVE, path, NULL);
}

static bool fs_create_symlink(void *context, const char *source,
                              const char *target) {
  return file_system_predicate(context, FILE_SYSTEM_CREATE_SYMLINK, source,
                               target);
}

static bool get_file_contents_in_runtime(build_system *system, const char *path,
                                         llb_data_t *data_out) {
  CAMLparam0();
  CAMLlocal2(argument, result);
  argument = caml_copy_string(path);
  if (!invoke(&system->owner,
              file_system_field(system, FILE_SYSTEM_GET_FILE_CONTENTS), 1,
              &argument, &result) ||
      !Is_block(result))
    CAMLreturnT(bool, false);
  *data_out = llbuild_data_copy_of_string(Field(result, 0));
  CAMLreturnT(bool, true);
}

static bool fs_get_file_contents(void *context, const char *path,
                                 llb_data_t *data_out) {
  build_system *system = context;
  if (llbuild_owner_has_failed(&system->owner))
    return false;
  callback_entry entry = llbuild_enter_callback();
  bool found = get_file_contents_in_runtime(system, path, data_out);
  llbuild_leave_callback(&system->owner, entry);
  return found;
}

static void get_info_in_runtime(build_system *system, int field,
                                const char *path,
                                llb_fs_file_info_t *data_out) {
  CAMLparam0();
  CAMLlocal2(argument, result);
  argument = caml_copy_string(path);
  if (invoke(&system->owner, file_system_field(system, field), 1, &argument,
             &result))
    *data_out = llbuild_fs_file_info_of_caml(result);
  CAMLreturn0;
}

static void get_info(build_system *system, int field, const char *path,
                     llb_fs_file_info_t *data_out) {
  memset(data_out, 0, sizeof *data_out);
  if (llbuild_owner_has_failed(&system->owner))
    return;
  callback_entry entry = llbuild_enter_callback();
  get_info_in_runtime(system, field, path, data_out);
  llbuild_leave_callback(&system->owner, entry);
}

static void fs_get_file_info(void *context, const char *path,
                             llb_fs_file_info_t *data_out) {
  get_info(context, FILE_SYSTEM_GET_FILE_INFO, path, data_out);
}

static void fs_get_link_info(void *context, const char *path,
                             llb_fs_file_info_t *data_out) {
  get_info(context, FILE_SYSTEM_GET_LINK_INFO, path, data_out);
}

/* Command interfaces and detached completions */

static void command_interface_release(command_interface *interface) {
  if (atomic_fetch_sub(&interface->references, 1) == 1)
    free(interface);
}

static void interface_block_finalize(value block) {
  command_interface_release(Pointer_field(block));
}

static struct custom_operations command_interface_operations = {
    "org.grain-lang.llbuild.command_interface",
    interface_block_finalize,
    custom_compare_default,
    custom_hash_default,
    custom_serialize_default,
    custom_deserialize_default,
    custom_compare_ext_default,
    custom_fixed_length_default,
};

static struct custom_operations completion_operations = {
    "org.grain-lang.llbuild.completion",
    interface_block_finalize,
    custom_compare_default,
    custom_hash_default,
    custom_serialize_default,
    custom_deserialize_default,
    custom_compare_ext_default,
    custom_fixed_length_default,
};

static command_interface *
command_interface_create(build_system *system,
                         llb_buildsystem_interface_t *build_interface,
                         llb_task_interface_t task_interface,
                         llb_buildsystem_queue_job_context_t *job_context) {
  command_interface *interface = calloc(1, sizeof(command_interface));
  interface->system = system;
  interface->build_interface = build_interface;
  interface->task_interface = task_interface;
  interface->job_context = job_context;
  atomic_init(&interface->valid, true);
  atomic_init(&interface->completed, false);
  atomic_init(&interface->references, 1);
  return interface;
}

static value wrap_interface(command_interface *interface,
                            struct custom_operations *operations) {
  value block = caml_alloc_custom(operations, sizeof(void *), 0, 1);
  Pointer_field(block) = interface;
  atomic_fetch_add(&interface->references, 1);
  return block;
}

static void command_interface_finish(command_interface *interface) {
  atomic_store(&interface->valid, false);
  command_interface_release(interface);
}

static command_interface *valid_interface(value block) {
  command_interface *interface = Pointer_field(block);
  if (!atomic_load(&interface->valid))
    caml_invalid_argument("Llbuild.Build_system.Command_interface: the "
                          "interface is only valid during its callback");
  return interface;
}

static void complete_detached(command_interface *interface,
                              llb_buildsystem_command_result_t result,
                              llb_build_value *build_value) {
  atomic_store(&interface->valid, false);
  interface->result_function(interface->result_context, result, build_value);
}

/* External commands */

static void command_configure(
    void *context, llb_buildsystem_command_t *command,
    void (*single)(llb_buildsystem_command_t *, llb_data_t, llb_data_t),
    void (*collection)(llb_buildsystem_command_t *, llb_data_t, llb_data_t *,
                       size_t),
    void (*map)(llb_buildsystem_command_t *, llb_data_t, llb_data_t *,
                llb_data_t *, size_t)) {
  command_context *command_context = context;
  callback_entry entry = llbuild_enter_callback();
  value attributes = Field(command_context->command, COMMAND_ATTRIBUTES);
  for (; attributes != Val_emptylist; attributes = Field(attributes, 1)) {
    value pair = Field(attributes, 0);
    value attribute = Field(pair, 1);
    llb_data_t name = llbuild_data_copy_of_string(Field(pair, 0));
    switch (Tag_val(attribute)) {
    case ATTRIBUTE_STRING: {
      llb_data_t attribute_value = llbuild_data_copy_of_string(Field(attribute, 0));
      single(command, name, attribute_value);
      llbuild_data_free(&attribute_value);
      break;
    }
    case ATTRIBUTE_LIST: {
      data_array values = llbuild_data_array_of_string_list(Field(attribute, 0));
      collection(command, name, values.items, values.count);
      llbuild_data_array_free(&values);
      break;
    }
    case ATTRIBUTE_MAP: {
      value pairs = Field(attribute, 0);
      size_t count = llbuild_list_length(pairs);
      llb_data_t *keys = calloc(count + 1, sizeof(llb_data_t));
      llb_data_t *values = calloc(count + 1, sizeof(llb_data_t));
      size_t index = 0;
      for (; pairs != Val_emptylist; pairs = Field(pairs, 1), index++) {
        keys[index] = llbuild_data_copy_of_string(Field(Field(pairs, 0), 0));
        values[index] = llbuild_data_copy_of_string(Field(Field(pairs, 0), 1));
      }
      map(command, name, keys, values, count);
      for (index = 0; index < count; index++) {
        llbuild_data_free(&keys[index]);
        llbuild_data_free(&values[index]);
      }
      free(keys);
      free(values);
      break;
    }
    }
    llbuild_data_free(&name);
  }
  llbuild_leave_callback(NULL, entry);
}

static void get_signature_in_runtime(command_context *command_context,
                                     llb_buildsystem_command_t *command,
                                     llb_data_t *data_out) {
  CAMLparam0();
  CAMLlocal2(argument, result);
  argument = command_value(command);
  if (invoke(&command_context->system->owner,
             Field(Field(command_context->command, COMMAND_SIGNATURE), 0), 1,
             &argument, &result))
    *data_out = llbuild_data_copy_of_string(result);
  CAMLreturn0;
}

static void command_get_signature(void *context,
                                  llb_buildsystem_command_t *command,
                                  llb_data_t *data_out) {
  command_context *command_context = context;
  *data_out = (llb_data_t){0, NULL};
  if (llbuild_owner_has_failed(&command_context->system->owner))
    return;
  callback_entry entry = llbuild_enter_callback();
  get_signature_in_runtime(command_context, command, data_out);
  llbuild_leave_callback(&command_context->system->owner, entry);
}

static void call_with_interface_in_runtime(command_context *command_context,
                                           int field, int extra_count,
                                           value *extra,
                                           llb_buildsystem_command_t *command,
                                           command_interface *interface) {
  CAMLparam0();
  CAMLlocalN(arguments, 4);
  arguments[0] = command_value(command);
  arguments[1] = wrap_interface(interface, &command_interface_operations);
  for (int index = 0; index < extra_count; index++)
    arguments[2 + index] = extra[index];
  invoke(&command_context->system->owner,
         Field(command_context->command, field), 2 + extra_count, arguments,
         NULL);
  CAMLreturn0;
}

static void command_start(void *context, llb_buildsystem_command_t *command,
                          llb_buildsystem_interface_t *build_interface,
                          llb_task_interface_t task_interface) {
  command_context *command_context = context;
  build_system *system = command_context->system;
  if (llbuild_owner_has_failed(&system->owner))
    return;
  command_interface *interface =
      command_interface_create(system, build_interface, task_interface, NULL);
  callback_entry entry = llbuild_enter_callback();
  call_with_interface_in_runtime(command_context, COMMAND_START, 0, NULL,
                                 command, interface);
  command_interface_finish(interface);
  llbuild_leave_callback(&system->owner, entry);
}

static void provide_value_in_runtime(command_context *command_context,
                                     llb_buildsystem_command_t *command,
                                     command_interface *interface,
                                     const llb_build_value *build_value,
                                     uintptr_t input_id) {
  CAMLparam0();
  CAMLlocalN(extra, 2);
  extra[0] = Val_long(input_id);
  extra[1] = llbuild_ocaml_build_value_of_c((llb_build_value *)build_value);
  call_with_interface_in_runtime(command_context, COMMAND_PROVIDE_VALUE, 2,
                                 extra, command, interface);
  CAMLreturn0;
}

static void command_provide_value(void *context,
                                  llb_buildsystem_command_t *command,
                                  llb_buildsystem_interface_t *build_interface,
                                  llb_task_interface_t task_interface,
                                  const llb_build_value *build_value,
                                  uintptr_t input_id) {
  command_context *command_context = context;
  build_system *system = command_context->system;
  if (!llbuild_owner_has_failed(&system->owner)) {
    command_interface *interface =
        command_interface_create(system, build_interface, task_interface, NULL);
    callback_entry entry = llbuild_enter_callback();
    provide_value_in_runtime(command_context, command, interface, build_value,
                             input_id);
    command_interface_finish(interface);
    llbuild_leave_callback(&system->owner, entry);
  }
  llb_build_value_destroy((llb_build_value *)build_value);
}

static llb_build_value *execute_in_runtime(command_context *command_context,
                                           llb_buildsystem_command_t *command,
                                           command_interface *interface) {
  CAMLparam0();
  CAMLlocalN(arguments, 2);
  CAMLlocal2(result, build_value);
  arguments[0] = command_value(command);
  arguments[1] = wrap_interface(interface, &command_interface_operations);
  value execute = Field(Field(command_context->command, COMMAND_EXECUTION), 0);
  if (!invoke(&command_context->system->owner, execute, 2, arguments,
              &result)) {
    pending_command_result = llb_buildsystem_command_result_failed;
    CAMLreturnT(llb_build_value *, llb_build_value_make_invalid());
  }
  pending_command_result = Int_val(Field(result, 0));
  build_value = Field(result, 1);
  if (pending_command_result != llb_buildsystem_command_result_succeeded ||
      !Is_block(build_value))
    CAMLreturnT(llb_build_value *, llb_build_value_make_invalid());
  CAMLreturnT(llb_build_value *, llbuild_c_build_value_of_caml(Field(build_value, 0)));
}

static llb_build_value *
command_execute_ex(void *context, llb_buildsystem_command_t *command,
                   llb_buildsystem_interface_t *build_interface,
                   llb_task_interface_t task_interface,
                   llb_buildsystem_queue_job_context_t *job_context) {
  command_context *command_context = context;
  build_system *system = command_context->system;
  if (llbuild_owner_has_failed(&system->owner)) {
    pending_command_result = llb_buildsystem_command_result_cancelled;
    return llb_build_value_make_invalid();
  }
  command_interface *interface = command_interface_create(
      system, build_interface, task_interface, job_context);
  callback_entry entry = llbuild_enter_callback();
  llb_build_value *result = execute_in_runtime(command_context, command,
                                               interface);
  command_interface_finish(interface);
  llbuild_leave_callback(&system->owner, entry);
  return result;
}

static llb_buildsystem_command_result_t
command_execute(void *context, llb_buildsystem_command_t *command,
                llb_buildsystem_interface_t *build_interface,
                llb_task_interface_t task_interface,
                llb_buildsystem_queue_job_context_t *job_context) {
  return pending_command_result;
}

static void execute_detached_in_runtime(command_context *command_context,
                                        llb_buildsystem_command_t *command,
                                        command_interface *interface) {
  CAMLparam0();
  CAMLlocalN(arguments, 3);
  arguments[0] = command_value(command);
  arguments[1] = wrap_interface(interface, &command_interface_operations);
  arguments[2] = wrap_interface(interface, &completion_operations);
  value execution = Field(command_context->command, COMMAND_EXECUTION);
  invoke(&command_context->system->owner, Field(execution, DETACHED_START), 3,
         arguments, NULL);
  CAMLreturn0;
}

static void command_execute_detached(
    void *context, llb_buildsystem_command_t *command,
    llb_buildsystem_interface_t *build_interface,
    llb_task_interface_t task_interface,
    llb_buildsystem_queue_job_context_t *job_context, void *result_context,
    void (*result_function)(void *, llb_buildsystem_command_result_t,
                            llb_build_value *)) {
  command_context *command_context = context;
  build_system *system = command_context->system;
  command_interface *interface = command_interface_create(
      system, build_interface, task_interface, job_context);
  interface->result_context = result_context;
  interface->result_function = result_function;
  if (!llbuild_owner_has_failed(&system->owner)) {
    callback_entry entry = llbuild_enter_callback();
    execute_detached_in_runtime(command_context, command, interface);
    llbuild_leave_callback(&system->owner, entry);
  }
  // completing takes llbuild locks that a cancelling thread holds while it
  // waits for the runtime, so a command that raised completes out here
  if (llbuild_owner_has_failed(&system->owner) &&
      !atomic_exchange(&interface->completed, true))
    complete_detached(interface, llb_buildsystem_command_result_failed, NULL);
  command_interface_release(interface);
}

static void cancel_detached_in_runtime(command_context *command_context) {
  CAMLparam0();
  CAMLlocal2(cancel, argument);
  cancel = Field(Field(command_context->command, COMMAND_EXECUTION),
                 DETACHED_CANCEL);
  if (Is_block(cancel)) {
    argument = command_value(command_context->handle);
    invoke(&command_context->system->owner, Field(cancel, 0), 1, &argument,
           NULL);
  }
  CAMLreturn0;
}

static void command_cancel_detached(void *context,
                                    llb_buildsystem_command_t *ignored) {
  command_context *command_context = context;
  callback_entry entry = llbuild_enter_callback();
  cancel_detached_in_runtime(command_context);
  llbuild_leave_callback(NULL, entry);
}

typedef struct {
  void *context;
  bool (*fallback)(void *, llb_buildsystem_command_t *, llb_build_value *);
  llb_buildsystem_command_t *command;
  llb_build_value *build_value;
  bool used;
  bool result;
  atomic_bool valid;
  atomic_int references;
} validity_fallback;

static void validity_fallback_release(validity_fallback *fallback) {
  if (atomic_fetch_sub(&fallback->references, 1) == 1)
    free(fallback);
}

static void validity_fallback_finalize(value block) {
  validity_fallback_release(Pointer_field(block));
}

static struct custom_operations validity_fallback_operations = {
    "org.grain-lang.llbuild.validity_fallback",
    validity_fallback_finalize,
    custom_compare_default,
    custom_hash_default,
    custom_serialize_default,
    custom_deserialize_default,
    custom_compare_ext_default,
    custom_fixed_length_default,
};

static bool run_fallback(validity_fallback *fallback) {
  if (!fallback->used) {
    fallback->used = true;
    fallback->result = fallback->fallback(fallback->context, fallback->command,
                                          fallback->build_value);
  }
  return fallback->result;
}

CAMLprim value llbuild_validity_fallback_check(value block) {
  validity_fallback *fallback = Pointer_field(block);
  if (!atomic_load(&fallback->valid))
    caml_invalid_argument("Llbuild.Build_system: the default validity check is "
                          "only valid during is_result_valid");
  runtime_state previous = llbuild_runtime_state_enter_held();
  bool result = run_fallback(fallback);
  llbuild_runtime_state_restore(previous);
  return Val_bool(result);
}

static bool is_result_valid_in_runtime(command_context *command_context,
                                       validity_fallback *fallback) {
  CAMLparam0();
  CAMLlocalN(arguments, 4);
  CAMLlocal1(result);
  const value *check = caml_named_value("llbuild.check_result_validity");
  arguments[0] = Field(Field(command_context->command, COMMAND_IS_RESULT_VALID), 0);
  arguments[1] = command_value(fallback->command);
  arguments[2] = llbuild_ocaml_build_value_of_c(fallback->build_value);
  arguments[3] =
      caml_alloc_custom(&validity_fallback_operations, sizeof(void *), 0, 1);
  Pointer_field(arguments[3]) = fallback;
  atomic_fetch_add(&fallback->references, 1);
  if (!invoke(&command_context->system->owner, *check, 4, arguments, &result))
    CAMLreturnT(bool, false);
  CAMLreturnT(bool, Bool_val(result));
}

static bool command_is_result_valid_with_fallback(
    void *context, llb_buildsystem_command_t *command,
    const llb_build_value *build_value, void *fallback_context,
    bool (*fallback_function)(void *, llb_buildsystem_command_t *,
                              llb_build_value *)) {
  command_context *command_context = context;
  build_system *system = command_context->system;
  validity_fallback *fallback = calloc(1, sizeof(validity_fallback));
  fallback->context = fallback_context;
  fallback->fallback = fallback_function;
  fallback->command = command;
  fallback->build_value = (llb_build_value *)build_value;
  atomic_init(&fallback->valid, true);
  atomic_init(&fallback->references, 1);
  bool valid = false;
  if (!llbuild_owner_has_failed(&system->owner)) {
    callback_entry entry = llbuild_enter_callback();
    valid = is_result_valid_in_runtime(command_context, fallback);
    llbuild_leave_callback(&system->owner, entry);
  }
  // llbuild frees the fallback context only when it is called
  run_fallback(fallback);
  atomic_store(&fallback->valid, false);
  llb_build_value_destroy(fallback->build_value);
  validity_fallback_release(fallback);
  return valid && !llbuild_owner_has_failed(&system->owner);
}

static void command_destroy_context(void *context) {
  command_context *command_context = context;
  callback_entry entry = llbuild_enter_callback();
  caml_remove_generational_global_root(&command_context->command);
  llbuild_leave_callback(NULL, entry);
  free(command_context);
}

static llb_buildsystem_command_t *
create_external_command(build_system *system, value name, value command) {
  command_context *context = calloc(1, sizeof(command_context));
  context->system = system;
  context->command = command;
  caml_register_generational_global_root(&context->command);
  value execution = Field(command, COMMAND_EXECUTION);
  bool detached = Tag_val(execution) == EXECUTION_DETACHED;
  llb_buildsystem_external_command_delegate_t delegate = {
      .context = context,
      .configure = Field(command, COMMAND_ATTRIBUTES) == Val_emptylist
                       ? NULL
                       : command_configure,
      .get_signature =
          Is_block(Field(command, COMMAND_SIGNATURE)) ? command_get_signature
                                                      : NULL,
      .start = command_start,
      .provide_value = command_provide_value,
      .execute_command = detached ? NULL : command_execute,
      .execute_command_ex = detached ? NULL : command_execute_ex,
      .execute_command_detached = detached ? command_execute_detached : NULL,
      .cancel_detached_command =
          detached && Is_block(Field(execution, DETACHED_CANCEL))
              ? command_cancel_detached
              : NULL,
      .is_result_valid = NULL,
      .is_result_valid_with_fallback =
          Is_block(Field(command, COMMAND_IS_RESULT_VALID))
              ? command_is_result_valid_with_fallback
              : NULL,
      .destroy_context = command_destroy_context,
  };
  llb_data_t c_name = llbuild_data_copy_of_string(name);
  context->handle = llb_buildsystem_external_command_create(&c_name, delegate);
  llbuild_data_free(&c_name);
  return context->handle;
}

/* Tools */

static llb_buildsystem_command_t *
tool_create_in_runtime(tool_context *tool, int field, value name, value argument) {
  CAMLparam2(name, argument);
  CAMLlocal2(closure, result);
  closure = Field(tool->tool, field);
  if (field == TOOL_CREATE_CUSTOM_COMMAND) {
    if (!Is_block(closure))
      CAMLreturnT(llb_buildsystem_command_t *, NULL);
    closure = Field(closure, 0);
  }
  if (!invoke(&tool->system->owner, closure, 1, &argument, &result) ||
      !Is_block(result))
    CAMLreturnT(llb_buildsystem_command_t *, NULL);
  CAMLreturnT(llb_buildsystem_command_t *,
              create_external_command(tool->system, name, Field(result, 0)));
}

static llb_buildsystem_command_t *create_command_in_runtime(tool_context *tool,
                                                            const llb_data_t *name) {
  CAMLparam0();
  CAMLlocal1(name_value);
  name_value = llbuild_ocaml_string_of_data(name);
  CAMLreturnT(llb_buildsystem_command_t *,
              tool_create_in_runtime(tool, TOOL_CREATE_COMMAND, name_value,
                                     name_value));
}

static llb_buildsystem_command_t *tool_create_command(void *context,
                                                      const llb_data_t *name) {
  tool_context *tool = context;
  if (llbuild_owner_has_failed(&tool->system->owner))
    return NULL;
  callback_entry entry = llbuild_enter_callback();
  llb_buildsystem_command_t *command = create_command_in_runtime(tool, name);
  llbuild_leave_callback(&tool->system->owner, entry);
  return command;
}

static llb_buildsystem_command_t *
create_custom_command_in_runtime(tool_context *tool, const llb_build_key_t *key) {
  CAMLparam0();
  CAMLlocal2(key_value, name);
  key_value = llbuild_ocaml_build_key_of_c((llb_build_key_t *)key);
  name = Tag_val(key_value) == 1 ? Field(key_value, 0) : caml_copy_string("");
  CAMLreturnT(llb_buildsystem_command_t *,
              tool_create_in_runtime(tool, TOOL_CREATE_CUSTOM_COMMAND, name,
                                     key_value));
}

static llb_buildsystem_command_t *
tool_create_custom_command(void *context, const llb_build_key_t *key) {
  tool_context *tool = context;
  if (llbuild_owner_has_failed(&tool->system->owner))
    return NULL;
  callback_entry entry = llbuild_enter_callback();
  llb_buildsystem_command_t *command =
      create_custom_command_in_runtime(tool, key);
  llbuild_leave_callback(&tool->system->owner, entry);
  return command;
}

static void tool_destroy_context(void *context) {
  tool_context *tool = context;
  callback_entry entry = llbuild_enter_callback();
  caml_remove_generational_global_root(&tool->tool);
  llbuild_leave_callback(NULL, entry);
  free(tool);
}

static llb_buildsystem_tool_t *lookup_tool_in_runtime(build_system *system,
                                                      const llb_data_t *name) {
  CAMLparam0();
  CAMLlocal2(name_value, result);
  name_value = llbuild_ocaml_string_of_data(name);
  if (!invoke(&system->owner, delegate_field(system, DELEGATE_LOOKUP_TOOL), 1,
              &name_value, &result) ||
      !Is_block(result))
    CAMLreturnT(llb_buildsystem_tool_t *, NULL);
  tool_context *tool = calloc(1, sizeof(tool_context));
  tool->system = system;
  tool->tool = Field(result, 0);
  caml_register_generational_global_root(&tool->tool);
  llb_buildsystem_tool_delegate_t delegate = {
      .context = tool,
      .create_command = tool_create_command,
      .create_custom_command = tool_create_custom_command,
      .destroy_context = tool_destroy_context,
  };
  CAMLreturnT(llb_buildsystem_tool_t *,
              llb_buildsystem_tool_create(name, delegate));
}

static llb_buildsystem_tool_t *lookup_tool(void *context,
                                           const llb_data_t *name) {
  build_system *system = context;
  if (llbuild_owner_has_failed(&system->owner))
    return NULL;
  callback_entry entry = llbuild_enter_callback();
  llb_buildsystem_tool_t *tool = lookup_tool_in_runtime(system, name);
  llbuild_leave_callback(&system->owner, entry);
  return tool;
}

/* Description builder */

typedef struct {
  llb_buildsystem_description_builder_t *builder;
} description;

#define Builder_val(block) (((description *)Data_custom_val(block))->builder)

static struct custom_operations description_operations = {
    "org.grain-lang.llbuild.description",
    custom_finalize_default,
    custom_compare_default,
    custom_hash_default,
    custom_serialize_default,
    custom_deserialize_default,
    custom_compare_ext_default,
    custom_fixed_length_default,
};

static bool populate_in_runtime(build_system *system,
                                llb_buildsystem_description_builder_t *builder) {
  CAMLparam0();
  CAMLlocal1(block);
  block = caml_alloc_custom(&description_operations, sizeof(description), 0, 1);
  Builder_val(block) = builder;
  bool populated = invoke(&system->owner, system->populate_description, 1,
                          &block, NULL);
  Builder_val(block) = NULL;
  caml_modify_generational_global_root(&system->populate_description,
                                       Val_unit);
  CAMLreturnT(bool, populated);
}

static bool populate_description(void *context,
                                 llb_buildsystem_description_builder_t *builder) {
  build_system *system = context;
  if (llbuild_owner_has_failed(&system->owner))
    return false;
  callback_entry entry = llbuild_enter_callback();
  bool populated = populate_in_runtime(system, builder);
  llbuild_leave_callback(&system->owner, entry);
  return populated;
}

static llb_buildsystem_description_builder_t *live_builder(value block) {
  llb_buildsystem_description_builder_t *builder = Builder_val(block);
  if (builder == NULL)
    caml_invalid_argument("Llbuild.Build_system.Description: the description "
                          "is only valid while it is being populated");
  return builder;
}

CAMLprim value llbuild_description_set_file_system_mode(value block,
                                                        value mode) {
  llb_buildsystem_description_builder_t *builder = live_builder(block);
  runtime_state previous = llbuild_runtime_state_enter_held();
  llb_buildsystem_description_builder_set_file_system_mode(
      builder, (llb_buildsystem_file_system_mode_t)Int_val(mode));
  llbuild_runtime_state_restore(previous);
  return Val_unit;
}

CAMLprim value llbuild_description_add_target(value block, value name,
                                              value nodes) {
  llb_buildsystem_description_builder_t *builder = live_builder(block);
  llb_data_t c_name = llbuild_data_copy_of_string(name);
  data_array c_nodes = llbuild_data_array_of_string_list(nodes);
  runtime_state previous = llbuild_runtime_state_enter_held();
  llb_buildsystem_description_builder_add_target(builder, &c_name,
                                                 c_nodes.items, c_nodes.count);
  llbuild_runtime_state_restore(previous);
  llbuild_data_array_free(&c_nodes);
  llbuild_data_free(&c_name);
  return Val_unit;
}

CAMLprim value llbuild_description_set_default_target(value block,
                                                      value name) {
  llb_buildsystem_description_builder_t *builder = live_builder(block);
  llb_data_t c_name = llbuild_data_copy_of_string(name);
  runtime_state previous = llbuild_runtime_state_enter_held();
  bool set =
      llb_buildsystem_description_builder_set_default_target(builder, &c_name);
  llbuild_runtime_state_restore(previous);
  llbuild_data_free(&c_name);
  return Val_bool(set);
}

typedef struct {
  data_array keys;
  data_array values;
} data_pairs;

static data_pairs data_pairs_of_list(value pairs) {
  size_t count = llbuild_list_length(pairs);
  data_pairs result = {{count, calloc(count + 1, sizeof(llb_data_t))},
                       {count, calloc(count + 1, sizeof(llb_data_t))}};
  size_t index = 0;
  for (; pairs != Val_emptylist; pairs = Field(pairs, 1), index++) {
    result.keys.items[index] = llbuild_data_copy_of_string(Field(Field(pairs, 0), 0));
    result.values.items[index] = llbuild_data_copy_of_string(Field(Field(pairs, 0), 1));
  }
  return result;
}

static void data_pairs_free(data_pairs *pairs) {
  llbuild_data_array_free(&pairs->keys);
  llbuild_data_array_free(&pairs->values);
}

typedef struct {
  bool (*single)(llb_buildsystem_description_builder_t *, void *,
                 const llb_data_t *, const llb_data_t *);
  bool (*list)(llb_buildsystem_description_builder_t *, void *,
               const llb_data_t *, const llb_data_t *, uint64_t);
  bool (*map)(llb_buildsystem_description_builder_t *, void *,
              const llb_data_t *, const llb_data_t *, const llb_data_t *,
              uint64_t);
} attribute_setters;

static bool set_attribute(llb_buildsystem_description_builder_t *builder,
                          void *subject, value name, value attribute,
                          attribute_setters setters) {
  llb_data_t c_name = llbuild_data_copy_of_string(name);
  bool set = false;
  runtime_state previous;
  switch (Tag_val(attribute)) {
  case ATTRIBUTE_STRING: {
    llb_data_t c_value = llbuild_data_copy_of_string(Field(attribute, 0));
    previous = llbuild_runtime_state_enter_held();
    set = setters.single(builder, subject, &c_name, &c_value);
    llbuild_runtime_state_restore(previous);
    llbuild_data_free(&c_value);
    break;
  }
  case ATTRIBUTE_LIST: {
    data_array values = llbuild_data_array_of_string_list(Field(attribute, 0));
    previous = llbuild_runtime_state_enter_held();
    set = setters.list(builder, subject, &c_name, values.items, values.count);
    llbuild_runtime_state_restore(previous);
    llbuild_data_array_free(&values);
    break;
  }
  case ATTRIBUTE_MAP: {
    data_pairs pairs = data_pairs_of_list(Field(attribute, 0));
    previous = llbuild_runtime_state_enter_held();
    set = setters.map(builder, subject, &c_name, pairs.keys.items,
                      pairs.values.items, pairs.keys.count);
    llbuild_runtime_state_restore(previous);
    data_pairs_free(&pairs);
    break;
  }
  }
  llbuild_data_free(&c_name);
  return set;
}

static bool node_single(llb_buildsystem_description_builder_t *builder,
                        void *node, const llb_data_t *name,
                        const llb_data_t *attribute_value) {
  return llb_buildsystem_description_builder_set_node_attribute(
      builder, node, name, attribute_value);
}

static bool node_list(llb_buildsystem_description_builder_t *builder,
                      void *node, const llb_data_t *name,
                      const llb_data_t *values, uint64_t count) {
  return llb_buildsystem_description_builder_set_node_attribute_list(
      builder, node, name, values, count);
}

static bool node_map(llb_buildsystem_description_builder_t *builder,
                     void *node, const llb_data_t *name, const llb_data_t *keys,
                     const llb_data_t *values, uint64_t count) {
  return llb_buildsystem_description_builder_set_node_attribute_map(
      builder, node, name, keys, values, count);
}

static bool command_single(llb_buildsystem_description_builder_t *builder,
                           void *command, const llb_data_t *name,
                           const llb_data_t *attribute_value) {
  return llb_buildsystem_description_builder_set_command_attribute(
      builder, command, name, attribute_value);
}

static bool command_list(llb_buildsystem_description_builder_t *builder,
                         void *command, const llb_data_t *name,
                         const llb_data_t *values, uint64_t count) {
  return llb_buildsystem_description_builder_set_command_attribute_list(
      builder, command, name, values, count);
}

static bool command_map(llb_buildsystem_description_builder_t *builder,
                        void *command, const llb_data_t *name,
                        const llb_data_t *keys, const llb_data_t *values,
                        uint64_t count) {
  return llb_buildsystem_description_builder_set_command_attribute_map(
      builder, command, name, keys, values, count);
}

CAMLprim value llbuild_description_set_node_attribute(value block, value node,
                                                      value name,
                                                      value attribute) {
  llb_buildsystem_description_builder_t *builder = live_builder(block);
  llb_data_t c_node = llbuild_data_copy_of_string(node);
  bool set = set_attribute(builder, &c_node, name, attribute,
                           (attribute_setters){node_single, node_list, node_map});
  llbuild_data_free(&c_node);
  return Val_bool(set);
}

CAMLprim value llbuild_description_add_environment_base(value block,
                                                        value name,
                                                        value bindings) {
  llb_buildsystem_description_builder_t *builder = live_builder(block);
  llb_data_t c_name = llbuild_data_copy_of_string(name);
  data_pairs pairs = data_pairs_of_list(bindings);
  runtime_state previous = llbuild_runtime_state_enter_held();
  bool added = llb_buildsystem_description_builder_add_environment_base(
      builder, &c_name, pairs.keys.items, pairs.values.items, pairs.keys.count);
  llbuild_runtime_state_restore(previous);
  data_pairs_free(&pairs);
  llbuild_data_free(&c_name);
  return Val_bool(added);
}

CAMLprim value llbuild_description_begin_command(value block, value name,
                                                 value tool) {
  CAMLparam3(block, name, tool);
  llb_buildsystem_description_builder_t *builder = live_builder(block);
  llb_data_t c_name = llbuild_data_copy_of_string(name);
  llb_data_t c_tool = llbuild_data_copy_of_string(tool);
  runtime_state previous = llbuild_runtime_state_enter_held();
  llb_buildsystem_command_t *command =
      llb_buildsystem_description_builder_begin_command(builder, &c_name,
                                                        &c_tool);
  llbuild_runtime_state_restore(previous);
  llbuild_data_free(&c_name);
  llbuild_data_free(&c_tool);
  if (command == NULL)
    CAMLreturn(Val_none);
  CAMLreturn(llbuild_ocaml_option_some(command_value(command)));
}

static value set_command_nodes(
    value block, value command, value nodes,
    void (*setter)(llb_buildsystem_description_builder_t *,
                   llb_buildsystem_command_t *, const llb_data_t *, uint64_t)) {
  llb_buildsystem_description_builder_t *builder = live_builder(block);
  data_array c_nodes = llbuild_data_array_of_string_list(nodes);
  runtime_state previous = llbuild_runtime_state_enter_held();
  setter(builder, command_of_value(command), c_nodes.items, c_nodes.count);
  llbuild_runtime_state_restore(previous);
  llbuild_data_array_free(&c_nodes);
  return Val_unit;
}

CAMLprim value llbuild_description_set_command_inputs(value block,
                                                      value command,
                                                      value nodes) {
  return set_command_nodes(block, command, nodes,
                           llb_buildsystem_description_builder_set_command_inputs);
}

CAMLprim value llbuild_description_set_command_outputs(value block,
                                                       value command,
                                                       value nodes) {
  return set_command_nodes(
      block, command, nodes,
      llb_buildsystem_description_builder_set_command_outputs);
}

CAMLprim value llbuild_description_set_command_description(value block,
                                                           value command,
                                                           value text) {
  llb_buildsystem_description_builder_t *builder = live_builder(block);
  llb_data_t c_text = llbuild_data_copy_of_string(text);
  runtime_state previous = llbuild_runtime_state_enter_held();
  llb_buildsystem_description_builder_set_command_description(
      builder, command_of_value(command), &c_text);
  llbuild_runtime_state_restore(previous);
  llbuild_data_free(&c_text);
  return Val_unit;
}

CAMLprim value llbuild_description_set_command_attribute(value block,
                                                         value command,
                                                         value name,
                                                         value attribute) {
  llb_buildsystem_description_builder_t *builder = live_builder(block);
  return Val_bool(set_attribute(
      builder, command_of_value(command), name, attribute,
      (attribute_setters){command_single, command_list, command_map}));
}

CAMLprim value llbuild_description_set_command_environment_base(value block,
                                                                value command,
                                                                value base) {
  llb_buildsystem_description_builder_t *builder = live_builder(block);
  llb_data_t c_base = llbuild_data_copy_of_string(base);
  runtime_state previous = llbuild_runtime_state_enter_held();
  bool set = llb_buildsystem_description_builder_set_command_environment_base(
      builder, command_of_value(command), &c_base);
  llbuild_runtime_state_restore(previous);
  llbuild_data_free(&c_base);
  return Val_bool(set);
}

CAMLprim value llbuild_description_finish_command(value block, value name,
                                                  value command) {
  llb_buildsystem_description_builder_t *builder = live_builder(block);
  llb_data_t c_name = llbuild_data_copy_of_string(name);
  runtime_state previous = llbuild_runtime_state_enter_held();
  llb_buildsystem_description_builder_finish_command(
      builder, &c_name, command_of_value(command));
  llbuild_runtime_state_restore(previous);
  llbuild_data_free(&c_name);
  return Val_unit;
}

CAMLprim value llbuild_description_set_perform_ownership_analysis(
    value block, value perform) {
  llb_buildsystem_description_builder_t *builder = live_builder(block);
  runtime_state previous = llbuild_runtime_state_enter_held();
  llb_buildsystem_description_builder_set_perform_ownership_analysis(
      builder, Bool_val(perform));
  llbuild_runtime_state_restore(previous);
  return Val_unit;
}

/* Build system */

#define System_val(block) ((build_system *)Pointer_field(block))

static struct custom_operations system_operations = {
    "org.grain-lang.llbuild.build_system",
    custom_finalize_default,
    custom_compare_default,
    custom_hash_default,
    custom_serialize_default,
    custom_deserialize_default,
    custom_compare_ext_default,
    custom_fixed_length_default,
};

static build_system *live_system(value block) {
  build_system *system = System_val(block);
  if (system == NULL)
    caml_invalid_argument(
        "Llbuild.Build_system: the build system has been destroyed");
  return system;
}

static c_string_array environment_of_option(value option) {
  if (Is_block(option)) {
    value bindings = Field(option, 0);
    size_t count = llbuild_list_length(bindings);
    c_string_array array = {count, calloc(count + 1, sizeof(char *))};
    size_t index = 0;
    for (; bindings != Val_emptylist; bindings = Field(bindings, 1), index++) {
      value key = Field(Field(bindings, 0), 0);
      value binding = Field(Field(bindings, 0), 1);
      size_t key_length = caml_string_length(key);
      size_t value_length = caml_string_length(binding);
      char *entry = malloc(key_length + value_length + 2);
      memcpy(entry, String_val(key), key_length);
      entry[key_length] = '=';
      memcpy(entry + key_length + 1, String_val(binding), value_length);
      entry[key_length + value_length + 1] = '\0';
      array.items[index] = entry;
    }
    return array;
  }
#ifdef _WIN32
  char **inherited = _environ;
#else
  char **inherited = environ;
#endif
  size_t count = 0;
  while (inherited != NULL && inherited[count] != NULL)
    count++;
  c_string_array array = {count, calloc(count + 1, sizeof(char *))};
  for (size_t index = 0; index < count; index++)
    array.items[index] = strdup(inherited[index]);
  return array;
}

static char *optional_c_string(value option) {
  return Is_block(option) ? llbuild_c_string_copy(Field(option, 0)) : NULL;
}

CAMLprim value llbuild_build_system_create(value invocation, value delegate,
                                           value description) {
  CAMLparam3(invocation, delegate, description);
  CAMLlocal1(block);
  build_system *system = calloc(1, sizeof(build_system));
  llbuild_owner_initialize(&system->owner, system_cancel);
  system->delegate = delegate;
  caml_register_generational_global_root(&system->delegate);
  system->populate_description =
      Is_block(description) ? Field(Field(description, 0), 1) : Val_unit;
  caml_register_generational_global_root(&system->populate_description);
  system->environment =
      environment_of_option(Field(invocation, INVOCATION_ENVIRONMENT));
  atomic_init(&system->building, false);

  bool has_file_system = Is_block(Field(delegate, DELEGATE_FILE_SYSTEM));
  llb_buildsystem_delegate_t c_delegate = {
      .context = system,
      .fs_create_directory = has_file_system ? fs_create_directory : NULL,
      .fs_get_file_contents = has_file_system ? fs_get_file_contents : NULL,
      .fs_remove = has_file_system ? fs_remove : NULL,
      .fs_get_file_info = has_file_system ? fs_get_file_info : NULL,
      .fs_get_link_info = has_file_system ? fs_get_link_info : NULL,
      .fs_create_symlink = has_file_system ? fs_create_symlink : NULL,
      .lookup_tool = lookup_tool,
      .handle_diagnostic = handle_diagnostic,
      .had_command_failure =
          Is_block(Field(delegate, DELEGATE_HAD_COMMAND_FAILURE))
              ? had_command_failure
              : NULL,
      .command_status_changed = command_status_changed,
      .command_preparing = command_preparing,
      .should_command_start =
          Is_block(Field(delegate, DELEGATE_SHOULD_COMMAND_START))
              ? should_command_start
              : NULL,
      .command_started = command_started,
      .command_finished = command_finished,
      .command_found_discovered_dependency =
          command_found_discovered_dependency,
      .command_had_error = command_had_error,
      .command_had_note = command_had_note,
      .command_had_warning = command_had_warning,
      .command_cannot_build_output_due_to_missing_inputs =
          command_cannot_build_output_due_to_missing_inputs,
      .choose_command_from_multiple_producers =
          Is_block(Field(delegate,
                         DELEGATE_CHOOSE_COMMAND_FROM_MULTIPLE_PRODUCERS))
              ? choose_command_from_multiple_producers
              : NULL,
      .cannot_build_node_due_to_multiple_producers =
          cannot_build_node_due_to_multiple_producers,
      .command_process_started = command_process_started,
      .command_process_had_error = command_process_had_error,
      .command_process_had_output = command_process_had_output,
      .command_process_finished = command_process_finished,
      .determined_rule_needs_to_run = determined_rule_needs_to_run,
      .cycle_detected = cycle_detected,
      .should_resolve_cycle =
          Is_block(Field(delegate, DELEGATE_SHOULD_RESOLVE_CYCLE))
              ? should_resolve_cycle
              : NULL,
  };

  char *build_file = llbuild_c_string_copy(Field(invocation, INVOCATION_BUILD_FILE));
  char *database_path =
      optional_c_string(Field(invocation, INVOCATION_DATABASE_PATH));
  char *trace_file_path =
      optional_c_string(Field(invocation, INVOCATION_TRACE_FILE_PATH));
  llb_buildsystem_invocation_t c_invocation = {
      .buildFilePath = build_file,
      .dbPath = database_path,
      .traceFilePath = trace_file_path,
      .environment = (const char *const *)system->environment.items,
      .showVerboseStatus =
          Bool_val(Field(invocation, INVOCATION_SHOW_VERBOSE_STATUS)),
      .useSerialBuild = Bool_val(Field(invocation, INVOCATION_SERIAL)),
      .schedulerAlgorithm = (llb_scheduler_algorithm_t)Int_val(
          Field(invocation, INVOCATION_SCHEDULER_ALGORITHM)),
      .schedulerLanes =
          (uint32_t)Long_val(Field(invocation, INVOCATION_SCHEDULER_LANES)),
      .qos = (llb_quality_of_service_t)Int_val(
          Field(invocation, INVOCATION_QUALITY_OF_SERVICE)),
  };

  runtime_state previous = llbuild_runtime_state_enter_held();
  if (Is_block(description)) {
    llb_data_t origin = llbuild_data_copy_of_string(Field(Field(description, 0), 0));
    system->handle = llb_buildsystem_create_with_description(
        c_delegate, c_invocation, &origin, system, populate_description);
    llbuild_data_free(&origin);
  } else {
    system->handle = llb_buildsystem_create(c_delegate, c_invocation);
  }
  llbuild_runtime_state_restore(previous);
  free(build_file);
  free(database_path);
  free(trace_file_path);

  block = caml_alloc_custom(&system_operations, sizeof(void *), 0, 1);
  Pointer_field(block) = system;
  CAMLreturn(block);
}

CAMLprim value llbuild_build_system_destroy(value block) {
  build_system *system = System_val(block);
  if (system == NULL)
    return Val_unit;
  if (atomic_load(&system->building))
    caml_invalid_argument("Llbuild.Build_system.destroy: a build is running");
  Pointer_field(block) = NULL;
  runtime_state previous = llbuild_runtime_state_enter_held();
  llb_buildsystem_destroy(system->handle);
  llbuild_runtime_state_restore(previous);
  caml_remove_generational_global_root(&system->delegate);
  caml_remove_generational_global_root(&system->populate_description);
  llbuild_c_string_array_free(&system->environment);
  llbuild_owner_finalize(&system->owner);
  free(system);
  return Val_unit;
}

static build_system *begin_blocking_call(value block) {
  build_system *system = live_system(block);
  if (atomic_exchange(&system->building, true))
    caml_invalid_argument(
        "Llbuild.Build_system: a build or initialization is already running");
  return system;
}

static bool initialize_released(build_system *system) {
  return llb_buildsystem_initialize(system->handle) &&
         !llbuild_owner_has_failed(&system->owner);
}

CAMLprim value llbuild_build_system_initialize(value block) {
  build_system *system = begin_blocking_call(block);
  runtime_state previous = llbuild_release_runtime();
  bool initialized = initialize_released(system);
  llbuild_reacquire_runtime(previous);
  atomic_store(&system->building, false);
  return Val_bool(initialized);
}

static value build_with(value block, value key,
                        bool (*build)(llb_buildsystem_t *, const llb_data_t *)) {
  build_system *system = begin_blocking_call(block);
  llb_data_t c_key = llbuild_data_copy_of_string(key);
  runtime_state previous = llbuild_release_runtime();
  bool succeeded = false;
  if (initialize_released(system)) {
    atomic_store(&system->owner.cancellable, true);
    succeeded = build(system->handle, &c_key);
    atomic_store(&system->owner.cancellable, false);
  }
  llbuild_reacquire_runtime(previous);
  llbuild_data_free(&c_key);
  atomic_store(&system->building, false);
  return Val_bool(succeeded && !llbuild_owner_has_failed(&system->owner));
}

CAMLprim value llbuild_build_system_build(value block, value target) {
  return build_with(block, target, llb_buildsystem_build);
}

CAMLprim value llbuild_build_system_build_node(value block, value node) {
  return build_with(block, node, llb_buildsystem_build_node);
}

CAMLprim value llbuild_build_system_cancel(value block) {
  build_system *system = live_system(block);
  // cancelling during initialization would deadlock inside llbuild, which
  // holds its state lock while it calls the description and tool callbacks
  if (!atomic_load(&system->owner.cancellable))
    return Val_unit;
  runtime_state previous = llbuild_release_runtime();
  llb_buildsystem_cancel(system->handle);
  llbuild_reacquire_runtime(previous);
  return Val_unit;
}

CAMLprim value llbuild_build_system_take_failure(value block) {
  return llbuild_owner_take_failure(&live_system(block)->owner);
}

/* Commands */

CAMLprim value llbuild_command_name(value command) {
  llb_data_t name = {0, NULL};
  llb_buildsystem_command_get_name(command_of_value(command), &name);
  return llbuild_ocaml_string_of_data(&name);
}

CAMLprim value llbuild_command_should_show_status(value command) {
  return Val_bool(
      llb_buildsystem_command_should_show_status(command_of_value(command)));
}

static value take_c_string(char *string) {
  value result = caml_copy_string(string == NULL ? "" : string);
  free(string);
  return result;
}

CAMLprim value llbuild_command_description(value command) {
  return take_c_string(
      llb_buildsystem_command_get_description(command_of_value(command)));
}

CAMLprim value llbuild_command_verbose_description(value command) {
  return take_c_string(llb_buildsystem_command_get_verbose_description(
      command_of_value(command)));
}

/* Command interface operations */

CAMLprim value llbuild_command_interface_request(value block, value key,
                                                 value input_id,
                                                 value single_use) {
  CAMLparam1(block);
  command_interface *interface = valid_interface(block);
  llb_build_key_t *c_key = llbuild_c_build_key_of_caml(key);
  uintptr_t c_input_id = (uintptr_t)Long_val(input_id);
  bool is_single_use = Bool_val(single_use);
  runtime_state previous = llbuild_release_runtime();
  if (is_single_use)
    llb_buildsystem_command_interface_task_needs_single_use_input(
        interface->task_interface, c_key, c_input_id);
  else
    llb_buildsystem_command_interface_task_needs_input(
        interface->task_interface, c_key, c_input_id);
  llbuild_reacquire_runtime(previous);
  llb_build_key_destroy(c_key);
  CAMLreturn(Val_unit);
}

CAMLprim value llbuild_command_interface_discovered_dependency(value block,
                                                               value key) {
  CAMLparam1(block);
  command_interface *interface = valid_interface(block);
  llb_build_key_t *c_key = llbuild_c_build_key_of_caml(key);
  runtime_state previous = llbuild_release_runtime();
  llb_buildsystem_command_interface_task_discovered_dependency(
      interface->task_interface, c_key);
  llbuild_reacquire_runtime(previous);
  llb_build_key_destroy(c_key);
  CAMLreturn(Val_unit);
}

CAMLprim value llbuild_command_interface_file_info(value block, value path) {
  CAMLparam1(block);
  command_interface *interface = valid_interface(block);
  char *c_path = llbuild_c_string_copy(path);
  runtime_state previous = llbuild_release_runtime();
  llb_build_value_file_info_t info =
      llb_buildsystem_command_interface_get_file_info(
          interface->build_interface, c_path);
  llbuild_reacquire_runtime(previous);
  free(c_path);
  CAMLreturn(llbuild_ocaml_file_info_of_build_value(info));
}

typedef struct {
  build_system *system;
  value options;
  llb_buildsystem_command_extended_result_t result;
  bool finished;
} spawn_context;

static void spawn_notify_in_runtime(spawn_context *spawn, int field,
                                    value argument) {
  CAMLparam1(argument);
  CAMLlocal1(handler);
  handler = Field(spawn->options, field);
  if (Is_block(handler))
    invoke(&spawn->system->owner, Field(handler, 0), 1, &argument, NULL);
  CAMLreturn0;
}

static void spawn_process_started(void *context, llbuild_pid_t pid) {
  spawn_context *spawn = context;
  if (llbuild_owner_has_failed(&spawn->system->owner))
    return;
  callback_entry entry = llbuild_enter_callback();
  spawn_notify_in_runtime(spawn, SPAWN_ON_STARTED,
                          Val_long(process_identifier(pid)));
  llbuild_leave_callback(&spawn->system->owner, entry);
}

static void spawn_data(spawn_context *spawn, int field,
                       const llb_data_t *data) {
  if (llbuild_owner_has_failed(&spawn->system->owner))
    return;
  callback_entry entry = llbuild_enter_callback();
  spawn_notify_in_runtime(spawn, field, llbuild_ocaml_string_of_data(data));
  llbuild_leave_callback(&spawn->system->owner, entry);
}

static void spawn_process_had_error(void *context, const llb_data_t *error) {
  spawn_data(context, SPAWN_ON_ERROR, error);
}

static void spawn_process_had_output(void *context, const llb_data_t *data) {
  spawn_data(context, SPAWN_ON_OUTPUT, data);
}

static void spawn_process_finished(
    void *context, const llb_buildsystem_command_extended_result_t *result) {
  spawn_context *spawn = context;
  spawn->result = *result;
  spawn->finished = true;
}

CAMLprim value llbuild_command_interface_spawn(value block, value arguments,
                                               value options) {
  CAMLparam3(block, arguments, options);
  command_interface *interface = valid_interface(block);
  if (interface->job_context == NULL)
    caml_invalid_argument("Llbuild.Build_system.Command_interface.spawn: "
                          "processes can only be spawned while executing");
  c_string_array c_arguments = llbuild_c_string_array_of_list(arguments);
  value environment = Field(options, SPAWN_ENVIRONMENT);
  size_t environment_count = llbuild_list_length(environment);
  char **keys = calloc(environment_count + 1, sizeof(char *));
  char **values = calloc(environment_count + 1, sizeof(char *));
  size_t index = 0;
  for (; environment != Val_emptylist;
       environment = Field(environment, 1), index++) {
    keys[index] = llbuild_c_string_copy(Field(Field(environment, 0), 0));
    values[index] = llbuild_c_string_copy(Field(Field(environment, 0), 1));
  }
  llb_data_t working_directory =
      llbuild_data_copy_of_string(Field(options, SPAWN_WORKING_DIRECTORY));
  spawn_context *spawn = calloc(1, sizeof(spawn_context));
  spawn->system = interface->system;
  spawn->options = options;
  caml_register_generational_global_root(&spawn->options);
  llb_buildsystem_spawn_delegate_t delegate = {
      .context = spawn,
      .process_started = spawn_process_started,
      .process_had_error = spawn_process_had_error,
      .process_had_output = spawn_process_had_output,
      .process_finished = spawn_process_finished,
  };
  bool can_safely_interrupt =
      Bool_val(Field(options, SPAWN_CAN_SAFELY_INTERRUPT));
  runtime_state previous = llbuild_release_runtime();
  bool succeeded = llb_buildsystem_command_interface_spawn_v2(
      interface->task_interface, interface->job_context,
      (const char *const *)c_arguments.items, (int32_t)c_arguments.count,
      (const char *const *)keys, (const char *const *)values,
      (int32_t)environment_count, &working_directory, can_safely_interrupt,
      &delegate);
  llbuild_reacquire_runtime(previous);
  caml_remove_generational_global_root(&spawn->options);
  for (index = 0; index < environment_count; index++) {
    free(keys[index]);
    free(values[index]);
  }
  free(keys);
  free(values);
  llbuild_data_free(&working_directory);
  llbuild_c_string_array_free(&c_arguments);
  llb_buildsystem_command_extended_result_t result = spawn->result;
  if (!spawn->finished) {
    memset(&result, 0, sizeof result);
    result.result = succeeded ? llb_buildsystem_command_result_succeeded
                              : llb_buildsystem_command_result_failed;
    result.exit_status = succeeded ? 0 : -1;
    result.pid = (llbuild_pid_t)-1;
  }
  free(spawn);
  CAMLreturn(ocaml_process_result(&result));
}

CAMLprim value llbuild_completion_complete(value block, value result) {
  command_interface *interface = Pointer_field(block);
  if (atomic_exchange(&interface->completed, true)) {
    if (llbuild_owner_has_failed(&interface->system->owner))
      return Val_unit;
    caml_invalid_argument("Llbuild.Build_system.Completion.complete: the "
                          "command has already completed");
  }
  llb_buildsystem_command_result_t status = Int_val(Field(result, 0));
  value build_value = Field(result, 1);
  llb_build_value *c_value = Is_block(build_value)
                                 ? llbuild_c_build_value_of_caml(Field(build_value, 0))
                                 : NULL;
  runtime_state previous = llbuild_release_runtime();
  complete_detached(interface, status, c_value);
  llbuild_reacquire_runtime(previous);
  return Val_unit;
}
