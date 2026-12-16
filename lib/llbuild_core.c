#include "llbuild_runtime.h"

#include <stdlib.h>
#include <string.h>

/*
 * Values cross the engine framed by one leading byte: 0 for a value an OCaml
 * task produced, 1 for a placeholder completed on behalf of a task whose
 * callbacks were skipped or raised. The core C API has no way to cancel a
 * build, so after an exception the remaining tasks complete with the
 * placeholder, and is_result_valid rejects it so that a database never keeps
 * one as up to date.
 */
enum { FRAME_VALUE = 0, FRAME_PLACEHOLDER = 1 };

enum { DELEGATE_LOOKUP_RULE, DELEGATE_ERROR, DELEGATE_CYCLE_DETECTED };
enum { RULE_CREATE_TASK, RULE_IS_RESULT_VALID, RULE_UPDATE_STATUS };
enum { TASK_START, TASK_PROVIDE_VALUE, TASK_INPUTS_AVAILABLE };

typedef struct rule_context rule_context;

typedef struct engine {
  llb_buildengine_t *handle;
  owner owner;
  value delegate;
  rule_context *rules;
  bool building;
} engine;

struct rule_context {
  engine *engine;
  llb_data_t key;
  value rule;
  rule_context *next;
};

typedef struct task_context {
  engine *engine;
  value task_and_interface;
  llb_task_interface_t task_interface;
  atomic_int references;
  bool destroyed;
  atomic_bool completed;
  atomic_bool completed_with_placeholder;
} task_context;

static void task_context_release(task_context *task) {
  if (atomic_fetch_sub(&task->references, 1) == 1)
    free(task);
}

#define Task_context_val(block) ((task_context *)Pointer_field(block))

static void task_interface_finalize(value block) {
  task_context_release(Task_context_val(block));
}

static struct custom_operations task_interface_operations = {
    "org.grain-lang.llbuild.task_interface",
    task_interface_finalize,
    custom_compare_default,
    custom_hash_default,
    custom_serialize_default,
    custom_deserialize_default,
    custom_compare_ext_default,
    custom_fixed_length_default,
};

static llb_data_t frame(uint8_t marker, const char *bytes, size_t length) {
  uint8_t *framed = malloc(length + 1);
  if (framed == NULL)
    caml_raise_out_of_memory();
  framed[0] = marker;
  if (length > 0)
    memcpy(framed + 1, bytes, length);
  return (llb_data_t){length + 1, framed};
}

static bool is_framed_value(const llb_data_t *data) {
  return data->length > 0 && data->data[0] == FRAME_VALUE;
}

static value ocaml_string_of_framed(const llb_data_t *data) {
  return llbuild_ocaml_string_of_bytes(data->data + 1, data->length - 1);
}

static void complete_with_placeholder(task_context *task) {
  if (atomic_exchange(&task->completed, true))
    return;
  atomic_store(&task->completed_with_placeholder, true);
  llb_data_t placeholder = frame(FRAME_PLACEHOLDER, NULL, 0);
  llb_buildengine_task_is_complete(task->task_interface, &placeholder, false);
  llbuild_data_free(&placeholder);
}

static bool task_is_runnable(task_context *task) {
  return Is_block(task->task_and_interface) &&
         !llbuild_owner_has_failed(&task->engine->owner);
}

/* Task delegate */

static void task_destroy_context(void *context) {
  task_context *task = context;
  callback_entry entry = llbuild_enter_callback();
  task->destroyed = true;
  caml_remove_generational_global_root(&task->task_and_interface);
  llbuild_leave_callback(NULL, entry);
  task_context_release(task);
}

static void call_task(task_context *task, int field, value argument) {
  CAMLparam1(argument);
  CAMLlocal2(task_record, interface);
  task_record = Field(task->task_and_interface, 0);
  interface = Field(task->task_and_interface, 1);
  value result = argument == Val_unit
                     ? caml_callback_exn(Field(task_record, field), interface)
                     : caml_callback2_exn(Field(task_record, field), interface,
                                          argument);
  if (Is_exception_result(result))
    llbuild_owner_record_failure(&task->engine->owner, Extract_exception(result));
  CAMLreturn0;
}

static void task_start(void *context, void *engine_context,
                       llb_task_interface_t task_interface) {
  task_context *task = context;
  task->task_interface = task_interface;
  if (!task_is_runnable(task))
    return;
  callback_entry entry = llbuild_enter_callback();
  call_task(task, TASK_START, Val_unit);
  llbuild_leave_callback(NULL, entry);
}

static void provide_value_in_runtime(task_context *task, uintptr_t input_id,
                                     const llb_data_t *data) {
  CAMLparam0();
  CAMLlocal3(task_record, interface, string);
  task_record = Field(task->task_and_interface, 0);
  interface = Field(task->task_and_interface, 1);
  string = ocaml_string_of_framed(data);
  value result = caml_callback3_exn(Field(task_record, TASK_PROVIDE_VALUE),
                                    interface, Val_long(input_id), string);
  if (Is_exception_result(result))
    llbuild_owner_record_failure(&task->engine->owner, Extract_exception(result));
  CAMLreturn0;
}

static void task_provide_value(void *context, void *engine_context,
                               llb_task_interface_t task_interface,
                               uintptr_t input_id, const llb_data_t *data) {
  task_context *task = context;
  task->task_interface = task_interface;
  if (!task_is_runnable(task) || !is_framed_value(data))
    return;
  callback_entry entry = llbuild_enter_callback();
  provide_value_in_runtime(task, input_id, data);
  llbuild_leave_callback(NULL, entry);
}

static void task_inputs_available(void *context, void *engine_context,
                                  llb_task_interface_t task_interface) {
  task_context *task = context;
  task->task_interface = task_interface;
  if (task_is_runnable(task)) {
    callback_entry entry = llbuild_enter_callback();
    call_task(task, TASK_INPUTS_AVAILABLE, Val_unit);
    llbuild_leave_callback(NULL, entry);
    if (llbuild_owner_has_failed(&task->engine->owner))
      complete_with_placeholder(task);
  } else {
    complete_with_placeholder(task);
  }
}

/* Rules */

static value lookup_rule_in_runtime(rule_context *rule) {
  CAMLparam0();
  CAMLlocal2(key, found);
  key = llbuild_ocaml_string_of_data(&rule->key);
  value result = caml_callback_exn(
      Field(rule->engine->delegate, DELEGATE_LOOKUP_RULE), key);
  if (Is_exception_result(result)) {
    llbuild_owner_record_failure(&rule->engine->owner, Extract_exception(result));
    CAMLreturn(Val_unit);
  }
  found = result;
  caml_modify_generational_global_root(&rule->rule, found);
  CAMLreturn(found);
}

static value create_task_in_runtime(rule_context *rule, task_context *task) {
  CAMLparam0();
  CAMLlocal3(rule_record, task_record, interface);
  CAMLlocal1(pair);
  rule_record = Is_block(rule->rule) ? rule->rule : lookup_rule_in_runtime(rule);
  if (!Is_block(rule_record) || llbuild_owner_has_failed(&rule->engine->owner))
    CAMLreturn(Val_unit);
  value result =
      caml_callback_exn(Field(rule_record, RULE_CREATE_TASK), Val_unit);
  if (Is_exception_result(result)) {
    llbuild_owner_record_failure(&rule->engine->owner, Extract_exception(result));
    CAMLreturn(Val_unit);
  }
  task_record = result;
  interface =
      caml_alloc_custom(&task_interface_operations, sizeof(void *), 0, 1);
  Pointer_field(interface) = task;
  atomic_fetch_add(&task->references, 1);
  pair = caml_alloc_tuple(2);
  Store_field(pair, 0, task_record);
  Store_field(pair, 1, interface);
  CAMLreturn(pair);
}

static llb_task_t *rule_create_task(void *context, void *engine_context) {
  rule_context *rule = context;
  task_context *task = calloc(1, sizeof(task_context));
  task->engine = rule->engine;
  task->task_and_interface = Val_unit;
  atomic_init(&task->references, 1);
  callback_entry entry = llbuild_enter_callback();
  caml_register_generational_global_root(&task->task_and_interface);
  if (!llbuild_owner_has_failed(&rule->engine->owner)) {
    value pair = create_task_in_runtime(rule, task);
    caml_modify_generational_global_root(&task->task_and_interface, pair);
  }
  llbuild_leave_callback(NULL, entry);
  llb_task_delegate_t delegate = {
      .context = task,
      .destroy_context = task_destroy_context,
      .start = task_start,
      .provide_value = task_provide_value,
      .inputs_available = task_inputs_available,
  };
  return llb_task_create(delegate);
}

static bool is_result_valid_in_runtime(rule_context *rule,
                                       const llb_data_t *data) {
  CAMLparam0();
  CAMLlocal2(validator, string);
  validator = Field(rule->rule, RULE_IS_RESULT_VALID);
  if (!Is_block(validator))
    CAMLreturnT(bool, true);
  string = ocaml_string_of_framed(data);
  value result = caml_callback_exn(Field(validator, 0), string);
  if (Is_exception_result(result)) {
    llbuild_owner_record_failure(&rule->engine->owner, Extract_exception(result));
    CAMLreturnT(bool, false);
  }
  CAMLreturnT(bool, Bool_val(result));
}

static bool rule_is_result_valid(void *context, void *engine_context,
                                 const llb_rule_t *c_rule,
                                 const llb_data_t *data) {
  rule_context *rule = context;
  if (!is_framed_value(data) || llbuild_owner_has_failed(&rule->engine->owner))
    return false;
  callback_entry entry = llbuild_enter_callback();
  bool valid = Is_block(rule->rule) && is_result_valid_in_runtime(rule, data);
  llbuild_leave_callback(NULL, entry);
  return valid;
}

static void update_status_in_runtime(rule_context *rule,
                                     llb_rule_status_kind_t kind) {
  CAMLparam0();
  CAMLlocal1(observer);
  observer = Field(rule->rule, RULE_UPDATE_STATUS);
  if (Is_block(observer)) {
    value result = caml_callback_exn(Field(observer, 0), Val_int(kind));
    if (Is_exception_result(result))
      llbuild_owner_record_failure(&rule->engine->owner, Extract_exception(result));
  }
  CAMLreturn0;
}

static void rule_update_status(void *context, void *engine_context,
                               llb_rule_status_kind_t kind) {
  rule_context *rule = context;
  if (llbuild_owner_has_failed(&rule->engine->owner))
    return;
  callback_entry entry = llbuild_enter_callback();
  if (Is_block(rule->rule))
    update_status_in_runtime(rule, kind);
  llbuild_leave_callback(NULL, entry);
}

/* Engine delegate */

static void engine_lookup_rule(void *context, const llb_data_t *key,
                               llb_rule_t *rule_out) {
  engine *engine = context;
  rule_context *rule = calloc(1, sizeof(rule_context));
  rule->engine = engine;
  rule->key.length = key->length;
  rule->key.data = malloc(key->length == 0 ? 1 : key->length);
  if (key->length > 0)
    memcpy((void *)rule->key.data, key->data, key->length);
  rule->rule = Val_unit;
  callback_entry entry = llbuild_enter_callback();
  caml_register_generational_global_root(&rule->rule);
  rule->next = engine->rules;
  engine->rules = rule;
  if (!llbuild_owner_has_failed(&engine->owner))
    lookup_rule_in_runtime(rule);
  llbuild_leave_callback(NULL, entry);
  rule_out->context = rule;
  rule_out->key = rule->key;
  rule_out->create_task = rule_create_task;
  rule_out->is_result_valid = rule_is_result_valid;
  rule_out->update_status = rule_update_status;
}

static void error_in_runtime(engine *engine, const char *message) {
  CAMLparam0();
  CAMLlocal1(string);
  string = caml_copy_string(message);
  value result =
      caml_callback_exn(Field(engine->delegate, DELEGATE_ERROR), string);
  if (Is_exception_result(result))
    llbuild_owner_record_failure(&engine->owner, Extract_exception(result));
  CAMLreturn0;
}

static void engine_error(void *context, const char *message) {
  engine *engine = context;
  callback_entry entry = llbuild_enter_callback();
  error_in_runtime(engine, message);
  llbuild_leave_callback(NULL, entry);
}

static void cycle_in_runtime(engine *engine, const llb_data_t *keys,
                             uint64_t count) {
  CAMLparam0();
  CAMLlocal3(list, cell, key);
  list = Val_emptylist;
  for (uint64_t index = count; index > 0; index--) {
    key = llbuild_ocaml_string_of_data(&keys[index - 1]);
    cell = caml_alloc_small(2, 0);
    Field(cell, 0) = key;
    Field(cell, 1) = list;
    list = cell;
  }
  value result =
      caml_callback_exn(Field(engine->delegate, DELEGATE_CYCLE_DETECTED), list);
  if (Is_exception_result(result))
    llbuild_owner_record_failure(&engine->owner, Extract_exception(result));
  CAMLreturn0;
}

static void engine_cycle_detected(void *context, const llb_data_t *keys,
                                  uint64_t count) {
  engine *engine = context;
  callback_entry entry = llbuild_enter_callback();
  cycle_in_runtime(engine, keys, count);
  llbuild_leave_callback(NULL, entry);
}

/* Stubs */

#define Engine_val(block) ((struct engine *)Pointer_field(block))

static struct custom_operations engine_operations = {
    "org.grain-lang.llbuild.engine",
    custom_finalize_default,
    custom_compare_default,
    custom_hash_default,
    custom_serialize_default,
    custom_deserialize_default,
    custom_compare_ext_default,
    custom_fixed_length_default,
};

static engine *live_engine(value block) {
  engine *engine = Engine_val(block);
  if (engine == NULL)
    caml_invalid_argument("Llbuild.Engine: engine has been destroyed");
  return engine;
}

CAMLprim value llbuild_engine_create(value delegate) {
  CAMLparam1(delegate);
  CAMLlocal1(block);
  engine *engine = calloc(1, sizeof(struct engine));
  llbuild_owner_initialize(&engine->owner, NULL);
  engine->delegate = delegate;
  caml_register_generational_global_root(&engine->delegate);
  llb_buildengine_delegate_t c_delegate = {
      .context = engine,
      .destroy_context = NULL,
      .lookup_rule = engine_lookup_rule,
      .error = engine_error,
      .cycle_detected = engine_cycle_detected,
  };
  runtime_state previous = llbuild_runtime_state_enter_held();
  engine->handle = llb_buildengine_create(c_delegate);
  llbuild_runtime_state_restore(previous);
  block = caml_alloc_custom(&engine_operations, sizeof(void *), 0, 1);
  Pointer_field(block) = engine;
  CAMLreturn(block);
}

CAMLprim value llbuild_engine_destroy(value block) {
  engine *engine = Engine_val(block);
  if (engine == NULL)
    return Val_unit;
  if (engine->building)
    caml_invalid_argument("Llbuild.Engine.destroy: a build is running");
  Pointer_field(block) = NULL;
  runtime_state previous = llbuild_runtime_state_enter_held();
  llb_buildengine_destroy(engine->handle);
  llbuild_runtime_state_restore(previous);
  for (rule_context *rule = engine->rules; rule != NULL;) {
    rule_context *next = rule->next;
    caml_remove_generational_global_root(&rule->rule);
    free((void *)rule->key.data);
    free(rule);
    rule = next;
  }
  caml_remove_generational_global_root(&engine->delegate);
  llbuild_owner_finalize(&engine->owner);
  free(engine);
  return Val_unit;
}

CAMLprim value llbuild_engine_attach_database(value block, value path,
                                              value schema_version) {
  CAMLparam3(block, path, schema_version);
  CAMLlocal2(message, result);
  engine *engine = live_engine(block);
  llb_data_t c_path = llbuild_data_copy_of_string(path);
  char *error = NULL;
  runtime_state previous = llbuild_runtime_state_enter_held();
  bool attached = llb_buildengine_attach_db(
      engine->handle, &c_path, (uint32_t)Long_val(schema_version), &error);
  llbuild_runtime_state_restore(previous);
  llbuild_data_free(&c_path);
  if (attached) {
    free(error);
    result = caml_alloc_small(1, 0);
    Field(result, 0) = Val_unit;
    CAMLreturn(result);
  }
  message = caml_copy_string(error == NULL ? "unknown error" : error);
  free(error);
  result = caml_alloc_small(1, 1);
  Field(result, 0) = message;
  CAMLreturn(result);
}

CAMLprim value llbuild_engine_build(value block, value key) {
  CAMLparam2(block, key);
  CAMLlocal1(string);
  engine *engine = live_engine(block);
  if (engine->building)
    caml_invalid_argument("Llbuild.Engine.build: a build is already running");
  llb_data_t c_key = llbuild_data_copy_of_string(key);
  llb_data_t result = {0, NULL};
  engine->building = true;
  runtime_state previous = llbuild_release_runtime();
  llb_buildengine_build(engine->handle, &c_key, &result);
  llbuild_reacquire_runtime(previous);
  engine->building = false;
  llbuild_data_free(&c_key);
  if (!is_framed_value(&result))
    CAMLreturn(Val_none);
  string = ocaml_string_of_framed(&result);
  CAMLreturn(llbuild_ocaml_option_some(string));
}

CAMLprim value llbuild_engine_take_failure(value block) {
  return llbuild_owner_take_failure(&live_engine(block)->owner);
}

static task_context *active_task(value interface) {
  task_context *task = Task_context_val(interface);
  if (task->destroyed || atomic_load(&task->completed))
    caml_invalid_argument(
        "Llbuild.Engine.Task_interface: the task has already completed");
  return task;
}

CAMLprim value llbuild_task_request(value interface, value key,
                                    value input_id) {
  task_context *task = active_task(interface);
  llb_data_t c_key = llbuild_data_copy_of_string(key);
  runtime_state previous = llbuild_runtime_state_enter_held();
  llb_buildengine_task_needs_input(task->task_interface, &c_key,
                                   (uintptr_t)Long_val(input_id));
  llbuild_runtime_state_restore(previous);
  llbuild_data_free(&c_key);
  return Val_unit;
}

CAMLprim value llbuild_task_must_follow(value interface, value key) {
  task_context *task = active_task(interface);
  llb_data_t c_key = llbuild_data_copy_of_string(key);
  runtime_state previous = llbuild_runtime_state_enter_held();
  llb_buildengine_task_must_follow(task->task_interface, &c_key);
  llbuild_runtime_state_restore(previous);
  llbuild_data_free(&c_key);
  return Val_unit;
}

CAMLprim value llbuild_task_discovered_dependency(value interface, value key) {
  task_context *task = active_task(interface);
  llb_data_t c_key = llbuild_data_copy_of_string(key);
  runtime_state previous = llbuild_runtime_state_enter_held();
  llb_buildengine_task_discovered_dependency(task->task_interface, &c_key);
  llbuild_runtime_state_restore(previous);
  llbuild_data_free(&c_key);
  return Val_unit;
}

CAMLprim value llbuild_task_complete(value interface, value result,
                                     value force_change) {
  CAMLparam1(interface);
  if (atomic_load(&Task_context_val(interface)->completed_with_placeholder))
    CAMLreturn(Val_unit);
  task_context *task = active_task(interface);
  llb_data_t framed = frame(FRAME_VALUE, String_val(result),
                            caml_string_length(result));
  if (atomic_exchange(&task->completed, true)) {
    llbuild_data_free(&framed);
    caml_invalid_argument(
        "Llbuild.Engine.Task_interface: the task has already completed");
  }
  bool force = Bool_val(force_change);
  // llbuild destroys tasks under the task table lock this call also takes
  runtime_state previous = llbuild_release_runtime();
  llb_buildengine_task_is_complete(task->task_interface, &framed, force);
  llbuild_reacquire_runtime(previous);
  llbuild_data_free(&framed);
  CAMLreturn(Val_unit);
}
