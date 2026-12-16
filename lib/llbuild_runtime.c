#include "llbuild_runtime.h"

#include <stdlib.h>
#include <string.h>

static _Thread_local runtime_state current_runtime_state = RUNTIME_UNKNOWN;

runtime_state llbuild_runtime_state_enter_held(void) {
  runtime_state previous = current_runtime_state;
  current_runtime_state = RUNTIME_HELD;
  return previous;
}

void llbuild_runtime_state_restore(runtime_state previous) {
  current_runtime_state = previous;
}

runtime_state llbuild_release_runtime(void) {
  runtime_state previous = current_runtime_state;
  current_runtime_state = RUNTIME_RELEASED;
  caml_release_runtime_system();
  return previous;
}

void llbuild_reacquire_runtime(runtime_state previous) {
  caml_acquire_runtime_system();
  current_runtime_state = previous;
}

callback_entry llbuild_enter_callback(void) {
  callback_entry entry = {current_runtime_state, false};
  switch (entry.previous) {
  case RUNTIME_HELD:
    break;
  case RUNTIME_RELEASED:
    caml_acquire_runtime_system();
    break;
  case RUNTIME_UNKNOWN:
    entry.registered = caml_c_thread_register() != 0;
    caml_acquire_runtime_system();
    break;
  }
  current_runtime_state = RUNTIME_HELD;
  return entry;
}

static void run_pending_cancel(owner *owner) {
  if (owner->cancel == NULL || !atomic_load(&owner->cancellable))
    return;
  if (atomic_exchange(&owner->cancel_pending, false))
    owner->cancel(owner);
}

void llbuild_leave_callback(owner *owner, callback_entry entry) {
  current_runtime_state = entry.previous;
  switch (entry.previous) {
  case RUNTIME_HELD:
    return;
  case RUNTIME_RELEASED:
    caml_release_runtime_system();
    break;
  case RUNTIME_UNKNOWN:
    caml_release_runtime_system();
    if (entry.registered)
      caml_c_thread_unregister();
    break;
  }
  // llbuild can call back into OCaml while cancelling, so only cancel once
  // this thread no longer holds the runtime
  if (owner != NULL)
    run_pending_cancel(owner);
}

void llbuild_owner_initialize(owner *owner, void (*cancel)(struct owner *owner)) {
  owner->failure = Val_unit;
  caml_register_generational_global_root(&owner->failure);
  atomic_init(&owner->failed, false);
  atomic_init(&owner->cancel_pending, false);
  atomic_init(&owner->cancellable, false);
  owner->cancel = cancel;
}

void llbuild_owner_finalize(owner *owner) {
  caml_remove_generational_global_root(&owner->failure);
}

bool llbuild_owner_has_failed(owner *owner) { return atomic_load(&owner->failed); }

void llbuild_owner_record_failure(owner *owner, value exception) {
  CAMLparam1(exception);
  CAMLlocal1(captured);
  if (atomic_exchange(&owner->failed, true))
    CAMLreturn0;
  const value *capture = caml_named_value("llbuild.capture_failure");
  value result = capture == NULL ? Val_unit : caml_callback_exn(*capture, exception);
  if (capture == NULL || Is_exception_result(result)) {
    captured = caml_alloc_tuple(2);
    Store_field(captured, 0, exception);
    Store_field(captured, 1, Atom(0));
  } else {
    captured = result;
  }
  caml_modify_generational_global_root(&owner->failure, captured);
  atomic_store(&owner->cancel_pending, true);
  CAMLreturn0;
}

value llbuild_owner_take_failure(owner *owner) {
  CAMLparam0();
  CAMLlocal1(result);
  if (!atomic_load(&owner->failed))
    CAMLreturn(Val_none);
  result = llbuild_ocaml_option_some(owner->failure);
  caml_modify_generational_global_root(&owner->failure, Val_unit);
  atomic_store(&owner->cancel_pending, false);
  atomic_store(&owner->failed, false);
  CAMLreturn(result);
}

value llbuild_ocaml_string_of_bytes(const void *bytes, size_t length) {
  value string = caml_alloc_string(length);
  if (length > 0)
    memcpy((char *)Bytes_val(string), bytes, length);
  return string;
}

value llbuild_ocaml_string_of_data(const llb_data_t *data) {
  return llbuild_ocaml_string_of_bytes(data->data, data->length);
}

llb_data_t llbuild_data_copy_of_string(value string) {
  size_t length = caml_string_length(string);
  uint8_t *bytes = malloc(length + 1);
  if (bytes == NULL)
    caml_raise_out_of_memory();
  memcpy(bytes, String_val(string), length);
  bytes[length] = 0;
  return (llb_data_t){length, bytes};
}

void llbuild_data_free(llb_data_t *data) {
  free((void *)data->data);
  data->data = NULL;
  data->length = 0;
}

char *llbuild_c_string_copy(value string) {
  return (char *)llbuild_data_copy_of_string(string).data;
}

size_t llbuild_list_length(value list) {
  size_t length = 0;
  for (; list != Val_emptylist; list = Field(list, 1))
    length++;
  return length;
}

data_array llbuild_data_array_of_string_list(value list) {
  data_array array = {llbuild_list_length(list), NULL};
  array.items = calloc(array.count == 0 ? 1 : array.count, sizeof(llb_data_t));
  if (array.items == NULL)
    caml_raise_out_of_memory();
  size_t index = 0;
  for (; list != Val_emptylist; list = Field(list, 1))
    array.items[index++] = llbuild_data_copy_of_string(Field(list, 0));
  return array;
}

void llbuild_data_array_free(data_array *array) {
  for (size_t index = 0; index < array->count; index++)
    llbuild_data_free(&array->items[index]);
  free(array->items);
  array->items = NULL;
  array->count = 0;
}

c_string_array llbuild_c_string_array_of_list(value list) {
  c_string_array array = {llbuild_list_length(list), NULL};
  array.items = calloc(array.count + 1, sizeof(char *));
  if (array.items == NULL)
    caml_raise_out_of_memory();
  size_t index = 0;
  for (; list != Val_emptylist; list = Field(list, 1))
    array.items[index++] = llbuild_c_string_copy(Field(list, 0));
  return array;
}

void llbuild_c_string_array_free(c_string_array *array) {
  for (size_t index = 0; index < array->count; index++)
    free(array->items[index]);
  free(array->items);
  array->items = NULL;
  array->count = 0;
}

void llbuild_string_collector_add(string_collector *collector, const void *bytes,
                          size_t length) {
  if (collector->count == collector->capacity) {
    size_t capacity = collector->capacity == 0 ? 8 : collector->capacity * 2;
    collector->items = realloc(collector->items, capacity * sizeof(char *));
    collector->lengths =
        realloc(collector->lengths, capacity * sizeof(size_t));
    collector->capacity = capacity;
  }
  char *copy = malloc(length == 0 ? 1 : length);
  if (length > 0)
    memcpy(copy, bytes, length);
  collector->items[collector->count] = copy;
  collector->lengths[collector->count] = length;
  collector->count++;
}

void llbuild_string_collector_iterate(void *context, llb_data_t data) {
  llbuild_string_collector_add(context, data.data, data.length);
}

value llbuild_string_collector_to_list(string_collector *collector) {
  CAMLparam0();
  CAMLlocal3(list, cell, string);
  list = Val_emptylist;
  for (size_t index = collector->count; index > 0; index--) {
    string = llbuild_ocaml_string_of_bytes(collector->items[index - 1],
                                  collector->lengths[index - 1]);
    cell = caml_alloc_small(2, 0);
    Field(cell, 0) = string;
    Field(cell, 1) = list;
    list = cell;
  }
  for (size_t index = 0; index < collector->count; index++)
    free(collector->items[index]);
  free(collector->items);
  free(collector->lengths);
  *collector = (string_collector){0};
  CAMLreturn(list);
}

value llbuild_ocaml_tagged(int tag, value contents) {
  CAMLparam1(contents);
  CAMLlocal1(result);
  result = caml_alloc_small(1, tag);
  Field(result, 0) = contents;
  CAMLreturn(result);
}

value llbuild_ocaml_option_some(value contents) {
  CAMLparam1(contents);
  CAMLlocal1(some);
  some = caml_alloc_small(1, 0);
  Field(some, 0) = contents;
  CAMLreturn(some);
}

static value ocaml_file_info(uint64_t device, uint64_t inode, uint64_t mode,
                            uint64_t size, uint64_t seconds,
                            uint64_t nanoseconds) {
  CAMLparam0();
  CAMLlocal5(info, timestamp, device_value, inode_value, size_value);
  CAMLlocal1(seconds_value);
  device_value = caml_copy_int64((int64_t)device);
  inode_value = caml_copy_int64((int64_t)inode);
  size_value = caml_copy_int64((int64_t)size);
  seconds_value = caml_copy_int64((int64_t)seconds);
  timestamp = caml_alloc_tuple(2);
  Store_field(timestamp, 0, seconds_value);
  Store_field(timestamp, 1, Val_long(nanoseconds));
  info = caml_alloc_tuple(5);
  Store_field(info, 0, device_value);
  Store_field(info, 1, inode_value);
  Store_field(info, 2, Val_long(mode));
  Store_field(info, 3, size_value);
  Store_field(info, 4, timestamp);
  CAMLreturn(info);
}

value llbuild_ocaml_file_info_of_fs(const llb_fs_file_info_t *info) {
  return ocaml_file_info(info->device, info->inode, info->mode, info->size,
                        info->mod_time.seconds, info->mod_time.nanoseconds);
}

llb_fs_file_info_t llbuild_fs_file_info_of_caml(value info) {
  value timestamp = Field(info, 4);
  return (llb_fs_file_info_t){
      .device = (uint64_t)Int64_val(Field(info, 0)),
      .inode = (uint64_t)Int64_val(Field(info, 1)),
      .mode = (uint64_t)Long_val(Field(info, 2)),
      .size = (uint64_t)Int64_val(Field(info, 3)),
      .mod_time = {(uint64_t)Int64_val(Field(timestamp, 0)),
                   (uint64_t)Long_val(Field(timestamp, 1))},
  };
}

value llbuild_ocaml_file_info_of_build_value(llb_build_value_file_info_t info) {
  return ocaml_file_info(info.device, info.inode, info.mode, info.size,
                        info.modTime.seconds, info.modTime.nanoseconds);
}

llb_build_value_file_info_t llbuild_build_value_file_info_of_caml(value info) {
  llb_fs_file_info_t fs_info = llbuild_fs_file_info_of_caml(info);
  return (llb_build_value_file_info_t){
      .device = fs_info.device,
      .inode = fs_info.inode,
      .mode = fs_info.mode,
      .size = fs_info.size,
      .modTime = {fs_info.mod_time.seconds, fs_info.mod_time.nanoseconds},
  };
}
