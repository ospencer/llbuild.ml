#include "llbuild_runtime.h"

#include <stdlib.h>
#include <string.h>

enum build_key_tag {
  BUILD_KEY_COMMAND,
  BUILD_KEY_CUSTOM_TASK,
  BUILD_KEY_DIRECTORY_CONTENTS,
  BUILD_KEY_FILTERED_DIRECTORY_CONTENTS,
  BUILD_KEY_DIRECTORY_TREE_SIGNATURE,
  BUILD_KEY_DIRECTORY_TREE_STRUCTURE_SIGNATURE,
  BUILD_KEY_NODE,
  BUILD_KEY_STAT,
  BUILD_KEY_TARGET,
  BUILD_KEY_UNKNOWN,
};

enum build_value_constant {
  BUILD_VALUE_INVALID,
  BUILD_VALUE_VIRTUAL_INPUT,
  BUILD_VALUE_MISSING_INPUT,
  BUILD_VALUE_MISSING_OUTPUT,
  BUILD_VALUE_FAILED_INPUT,
  BUILD_VALUE_FAILED_COMMAND,
  BUILD_VALUE_PROPAGATED_FAILURE_COMMAND,
  BUILD_VALUE_CANCELLED_COMMAND,
  BUILD_VALUE_SKIPPED_COMMAND,
  BUILD_VALUE_TARGET,
};

enum build_value_tag {
  BUILD_VALUE_EXISTING_INPUT,
  BUILD_VALUE_DIRECTORY_CONTENTS,
  BUILD_VALUE_DIRECTORY_TREE_SIGNATURE,
  BUILD_VALUE_DIRECTORY_TREE_STRUCTURE_SIGNATURE,
  BUILD_VALUE_STALE_FILE_REMOVAL,
  BUILD_VALUE_SUCCESSFUL_COMMAND,
  BUILD_VALUE_FILTERED_DIRECTORY_CONTENTS,
  BUILD_VALUE_SUCCESSFUL_COMMAND_WITH_OUTPUT_SIGNATURE,
};

static value take_strdup_data(llb_data_t data) {
  value string = llbuild_ocaml_string_of_data(&data);
  free((void *)data.data);
  return string;
}

static value build_key_string(llb_build_key_t *key,
                              void (*getter)(llb_build_key_t *, llb_data_t *)) {
  llb_data_t data = {0, NULL};
  getter(key, &data);
  return take_strdup_data(data);
}

static void collect_key_data(void *context, uint8_t *data, size_t count) {
  llbuild_string_collector_add(context, data, count);
}

static value ocaml_path_and_filters(
    llb_build_key_t *key, void (*path_getter)(llb_build_key_t *, llb_data_t *),
    void (*filters_getter)(llb_build_key_t *, void *, IteratorFunction),
    int tag) {
  CAMLparam0();
  CAMLlocal3(result, path, filters);
  string_collector collector = {0};
  path = build_key_string(key, path_getter);
  filters_getter(key, &collector, llbuild_string_collector_iterate);
  filters = llbuild_string_collector_to_list(&collector);
  result = caml_alloc(2, tag);
  Store_field(result, 0, path);
  Store_field(result, 1, filters);
  CAMLreturn(result);
}

value llbuild_ocaml_build_key_of_c(llb_build_key_t *key) {
  CAMLparam0();
  CAMLlocal3(result, name, data);
  switch (llb_build_key_get_kind(key)) {
  case llb_build_key_kind_command:
    result = llbuild_ocaml_tagged(BUILD_KEY_COMMAND,
                         build_key_string(key, llb_build_key_get_command_name));
    break;
  case llb_build_key_kind_custom_task: {
    llb_data_t task_data = {0, NULL};
    name = build_key_string(key, llb_build_key_get_custom_task_name);
    llb_build_key_get_custom_task_data_no_copy(key, &task_data);
    data = llbuild_ocaml_string_of_data(&task_data);
    result = caml_alloc(2, BUILD_KEY_CUSTOM_TASK);
    Store_field(result, 0, name);
    Store_field(result, 1, data);
    break;
  }
  case llb_build_key_kind_directory_contents:
    result =
        llbuild_ocaml_tagged(BUILD_KEY_DIRECTORY_CONTENTS,
                    build_key_string(key, llb_build_key_get_directory_path));
    break;
  case llb_build_key_kind_filtered_directory_contents:
    result = ocaml_path_and_filters(
        key, llb_build_key_get_filtered_directory_path,
        llb_build_key_get_filtered_directory_filters,
        BUILD_KEY_FILTERED_DIRECTORY_CONTENTS);
    break;
  case llb_build_key_kind_directory_tree_signature:
    result = ocaml_path_and_filters(
        key, llb_build_key_get_directory_tree_signature_path,
        llb_build_key_get_directory_tree_signature_filters,
        BUILD_KEY_DIRECTORY_TREE_SIGNATURE);
    break;
  case llb_build_key_kind_directory_tree_structure_signature:
    result = ocaml_path_and_filters(
        key, llb_build_key_get_directory_tree_structure_signature_path,
        llb_build_key_get_directory_tree_structure_signature_filters,
        BUILD_KEY_DIRECTORY_TREE_STRUCTURE_SIGNATURE);
    break;
  case llb_build_key_kind_node:
    result = llbuild_ocaml_tagged(BUILD_KEY_NODE,
                         build_key_string(key, llb_build_key_get_node_path));
    break;
  case llb_build_key_kind_stat:
    result = llbuild_ocaml_tagged(BUILD_KEY_STAT,
                         build_key_string(key, llb_build_key_get_stat_path));
    break;
  case llb_build_key_kind_target:
    result = llbuild_ocaml_tagged(BUILD_KEY_TARGET,
                         build_key_string(key, llb_build_key_get_target_name));
    break;
  default: {
    string_collector collector = {0};
    llb_build_key_get_key_data(key, &collector, collect_key_data);
    data = collector.count == 0
               ? caml_alloc_string(0)
               : llbuild_ocaml_string_of_bytes(collector.items[0], collector.lengths[0]);
    llbuild_string_collector_to_list(&collector);
    result = llbuild_ocaml_tagged(BUILD_KEY_UNKNOWN, data);
    break;
  }
  }
  CAMLreturn(result);
}

typedef llb_build_key_t *(*path_and_filters_constructor)(const char *,
                                                         const char *const *,
                                                         int32_t);

static llb_build_key_t *
c_path_and_filters(value key, path_and_filters_constructor constructor) {
  char *path = llbuild_c_string_copy(Field(key, 0));
  c_string_array filters = llbuild_c_string_array_of_list(Field(key, 1));
  llb_build_key_t *result = constructor(
      path, (const char *const *)filters.items, (int32_t)filters.count);
  llbuild_c_string_array_free(&filters);
  free(path);
  return result;
}

static llb_build_key_t *c_with_string(value string,
                                      llb_build_key_t *(*constructor)(const char *)) {
  char *copy = llbuild_c_string_copy(string);
  llb_build_key_t *result = constructor(copy);
  free(copy);
  return result;
}

llb_build_key_t *llbuild_c_build_key_of_caml(value key) {
  switch (Tag_val(key)) {
  case BUILD_KEY_COMMAND:
    return c_with_string(Field(key, 0), llb_build_key_make_command);
  case BUILD_KEY_CUSTOM_TASK: {
    char *name = llbuild_c_string_copy(Field(key, 0));
    llb_data_t data = llbuild_data_copy_of_string(Field(key, 1));
    llb_build_key_t *result = llb_build_key_make_custom_task_with_data(name, data);
    llbuild_data_free(&data);
    free(name);
    return result;
  }
  case BUILD_KEY_DIRECTORY_CONTENTS:
    return c_with_string(Field(key, 0), llb_build_key_make_directory_contents);
  case BUILD_KEY_FILTERED_DIRECTORY_CONTENTS:
    return c_path_and_filters(key, llb_build_key_make_filtered_directory_contents);
  case BUILD_KEY_DIRECTORY_TREE_SIGNATURE:
    return c_path_and_filters(key, llb_build_key_make_directory_tree_signature);
  case BUILD_KEY_DIRECTORY_TREE_STRUCTURE_SIGNATURE:
    return c_path_and_filters(
        key, llb_build_key_make_directory_tree_structure_signature);
  case BUILD_KEY_NODE:
    return c_with_string(Field(key, 0), llb_build_key_make_node);
  case BUILD_KEY_STAT:
    return c_with_string(Field(key, 0), llb_build_key_make_stat);
  case BUILD_KEY_TARGET:
    return c_with_string(Field(key, 0), llb_build_key_make_target);
  default: {
    llb_data_t data = llbuild_data_copy_of_string(Field(key, 0));
    llb_build_key_t *result = llb_build_key_make(&data);
    llbuild_data_free(&data);
    return result;
  }
  }
}

value llbuild_ocaml_build_key_list_of_c(llb_build_key_t **keys, uint64_t count) {
  CAMLparam0();
  CAMLlocal3(list, cell, key);
  list = Val_emptylist;
  for (uint64_t index = count; index > 0; index--) {
    key = llbuild_ocaml_build_key_of_c(keys[index - 1]);
    cell = caml_alloc_small(2, 0);
    Field(cell, 0) = key;
    Field(cell, 1) = list;
    list = cell;
  }
  CAMLreturn(list);
}

CAMLprim value llbuild_build_key_to_data(value key) {
  CAMLparam1(key);
  CAMLlocal1(result);
  llb_build_key_t *c_key = llbuild_c_build_key_of_caml(key);
  string_collector collector = {0};
  llb_build_key_get_key_data(c_key, &collector, collect_key_data);
  llb_build_key_destroy(c_key);
  result = collector.count == 0
               ? caml_alloc_string(0)
               : llbuild_ocaml_string_of_bytes(collector.items[0], collector.lengths[0]);
  llbuild_string_collector_to_list(&collector);
  CAMLreturn(result);
}

CAMLprim value llbuild_build_key_of_data(value data) {
  CAMLparam1(data);
  CAMLlocal1(result);
  llb_data_t copy = llbuild_data_copy_of_string(data);
  llb_build_key_t *key = llb_build_key_make(&copy);
  llbuild_data_free(&copy);
  result = llbuild_ocaml_build_key_of_c(key);
  llb_build_key_destroy(key);
  CAMLreturn(result);
}

static void collect_file_info(void *context, llb_build_value_file_info_t info) {
  llbuild_string_collector_add(context, &info, sizeof info);
}

static value ocaml_file_info_list(llb_build_value *build_value) {
  CAMLparam0();
  CAMLlocal3(list, cell, info);
  string_collector collector = {0};
  llb_build_value_get_file_infos(build_value, &collector, collect_file_info);
  list = Val_emptylist;
  for (size_t index = collector.count; index > 0; index--) {
    llb_build_value_file_info_t c_info;
    memcpy(&c_info, collector.items[index - 1], sizeof c_info);
    info = llbuild_ocaml_file_info_of_build_value(c_info);
    cell = caml_alloc_small(2, 0);
    Field(cell, 0) = info;
    Field(cell, 1) = list;
    list = cell;
  }
  for (size_t index = 0; index < collector.count; index++)
    free(collector.items[index]);
  free(collector.items);
  free(collector.lengths);
  CAMLreturn(list);
}

static value ocaml_string_list_of_value(
    llb_build_value *build_value,
    void (*getter)(llb_build_value *, void *, void (*)(void *, llb_data_t))) {
  string_collector collector = {0};
  getter(build_value, &collector, llbuild_string_collector_iterate);
  return llbuild_string_collector_to_list(&collector);
}

value llbuild_ocaml_build_value_of_c(llb_build_value *build_value) {
  CAMLparam0();
  CAMLlocal3(result, first, second);
  switch (llb_build_value_get_kind(build_value)) {
  case llb_build_value_kind_virtual_input:
    result = Val_int(BUILD_VALUE_VIRTUAL_INPUT);
    break;
  case llb_build_value_kind_existing_input:
    first = llbuild_ocaml_file_info_of_build_value(
        llb_build_value_get_output_info(build_value));
    result = llbuild_ocaml_tagged(BUILD_VALUE_EXISTING_INPUT, first);
    break;
  case llb_build_value_kind_missing_input:
    result = Val_int(BUILD_VALUE_MISSING_INPUT);
    break;
  case llb_build_value_kind_directory_contents:
    first = llbuild_ocaml_file_info_of_build_value(
        llb_build_value_get_output_info(build_value));
    second = ocaml_string_list_of_value(build_value,
                                       llb_build_value_get_directory_contents);
    result = caml_alloc(2, BUILD_VALUE_DIRECTORY_CONTENTS);
    Store_field(result, 0, first);
    Store_field(result, 1, second);
    break;
  case llb_build_value_kind_directory_tree_signature:
    first = caml_copy_int64(
        (int64_t)llb_build_value_get_directory_tree_signature(build_value));
    result = llbuild_ocaml_tagged(BUILD_VALUE_DIRECTORY_TREE_SIGNATURE, first);
    break;
  case llb_build_value_kind_directory_tree_structure_signature:
    first = caml_copy_int64(
        (int64_t)llb_build_value_get_directory_tree_structure_signature(
            build_value));
    result = llbuild_ocaml_tagged(BUILD_VALUE_DIRECTORY_TREE_STRUCTURE_SIGNATURE, first);
    break;
  case llb_build_value_kind_stale_file_removal:
    first = ocaml_string_list_of_value(build_value,
                                      llb_build_value_get_stale_file_list);
    result = llbuild_ocaml_tagged(BUILD_VALUE_STALE_FILE_REMOVAL, first);
    break;
  case llb_build_value_kind_missing_output:
    result = Val_int(BUILD_VALUE_MISSING_OUTPUT);
    break;
  case llb_build_value_kind_failed_input:
    result = Val_int(BUILD_VALUE_FAILED_INPUT);
    break;
  case llb_build_value_kind_successful_command:
    first = ocaml_file_info_list(build_value);
    result = llbuild_ocaml_tagged(BUILD_VALUE_SUCCESSFUL_COMMAND, first);
    break;
  case llb_build_value_kind_failed_command:
    result = Val_int(BUILD_VALUE_FAILED_COMMAND);
    break;
  case llb_build_value_kind_propagated_failure_command:
    result = Val_int(BUILD_VALUE_PROPAGATED_FAILURE_COMMAND);
    break;
  case llb_build_value_kind_cancelled_command:
    result = Val_int(BUILD_VALUE_CANCELLED_COMMAND);
    break;
  case llb_build_value_kind_skipped_command:
    result = Val_int(BUILD_VALUE_SKIPPED_COMMAND);
    break;
  case llb_build_value_kind_target:
    result = Val_int(BUILD_VALUE_TARGET);
    break;
  case llb_build_value_kind_filtered_directory_contents:
    first = ocaml_string_list_of_value(build_value,
                                      llb_build_value_get_directory_contents);
    result = llbuild_ocaml_tagged(BUILD_VALUE_FILTERED_DIRECTORY_CONTENTS, first);
    break;
  case llb_build_value_kind_successful_command_with_output_signature:
    first = ocaml_file_info_list(build_value);
    second = caml_copy_int64(
        (int64_t)llb_build_value_get_output_signature(build_value));
    result =
        caml_alloc(2, BUILD_VALUE_SUCCESSFUL_COMMAND_WITH_OUTPUT_SIGNATURE);
    Store_field(result, 0, first);
    Store_field(result, 1, second);
    break;
  default:
    result = Val_int(BUILD_VALUE_INVALID);
    break;
  }
  CAMLreturn(result);
}

static llb_build_value_file_info_t *file_infos_of_list(value list,
                                                       int32_t *count) {
  size_t length = llbuild_list_length(list);
  llb_build_value_file_info_t *infos =
      calloc(length == 0 ? 1 : length, sizeof(llb_build_value_file_info_t));
  size_t index = 0;
  for (; list != Val_emptylist; list = Field(list, 1))
    infos[index++] = llbuild_build_value_file_info_of_caml(Field(list, 0));
  *count = (int32_t)length;
  return infos;
}

static llb_build_value *c_with_string_list(
    value list, llb_build_value *(*constructor)(const char *const *, int32_t)) {
  c_string_array strings = llbuild_c_string_array_of_list(list);
  llb_build_value *result =
      constructor((const char *const *)strings.items, (int32_t)strings.count);
  llbuild_c_string_array_free(&strings);
  return result;
}

llb_build_value *llbuild_c_build_value_of_caml(value build_value) {
  if (Is_long(build_value)) {
    switch (Int_val(build_value)) {
    case BUILD_VALUE_VIRTUAL_INPUT:
      return llb_build_value_make_virtual_input();
    case BUILD_VALUE_MISSING_INPUT:
      return llb_build_value_make_missing_input();
    case BUILD_VALUE_MISSING_OUTPUT:
      return llb_build_value_make_missing_output();
    case BUILD_VALUE_FAILED_INPUT:
      return llb_build_value_make_failed_input();
    case BUILD_VALUE_FAILED_COMMAND:
      return llb_build_value_make_failed_command();
    case BUILD_VALUE_PROPAGATED_FAILURE_COMMAND:
      return llb_build_value_make_propagated_failure_command();
    case BUILD_VALUE_CANCELLED_COMMAND:
      return llb_build_value_make_cancelled_command();
    case BUILD_VALUE_SKIPPED_COMMAND:
      return llb_build_value_make_skipped_command();
    case BUILD_VALUE_TARGET:
      return llb_build_value_make_target();
    default:
      return llb_build_value_make_invalid();
    }
  }
  switch (Tag_val(build_value)) {
  case BUILD_VALUE_EXISTING_INPUT:
    return llb_build_value_make_existing_input(
        llbuild_build_value_file_info_of_caml(Field(build_value, 0)));
  case BUILD_VALUE_DIRECTORY_CONTENTS: {
    c_string_array contents = llbuild_c_string_array_of_list(Field(build_value, 1));
    llb_build_value *result = llb_build_value_make_directory_contents(
        llbuild_build_value_file_info_of_caml(Field(build_value, 0)),
        (const char *const *)contents.items, (int32_t)contents.count);
    llbuild_c_string_array_free(&contents);
    return result;
  }
  case BUILD_VALUE_DIRECTORY_TREE_SIGNATURE:
    return llb_build_value_make_directory_tree_signature(
        (uint64_t)Int64_val(Field(build_value, 0)));
  case BUILD_VALUE_DIRECTORY_TREE_STRUCTURE_SIGNATURE:
    return llb_build_value_make_directory_tree_structure_signature(
        (uint64_t)Int64_val(Field(build_value, 0)));
  case BUILD_VALUE_STALE_FILE_REMOVAL:
    return c_with_string_list(Field(build_value, 0),
                              llb_build_value_make_stale_file_removal);
  case BUILD_VALUE_SUCCESSFUL_COMMAND: {
    int32_t count;
    llb_build_value_file_info_t *infos =
        file_infos_of_list(Field(build_value, 0), &count);
    llb_build_value *result =
        llb_build_value_make_successful_command(infos, count);
    free(infos);
    return result;
  }
  case BUILD_VALUE_FILTERED_DIRECTORY_CONTENTS:
    return c_with_string_list(Field(build_value, 0),
                              llb_build_value_make_filtered_directory_contents);
  case BUILD_VALUE_SUCCESSFUL_COMMAND_WITH_OUTPUT_SIGNATURE: {
    int32_t count;
    llb_build_value_file_info_t *infos =
        file_infos_of_list(Field(build_value, 0), &count);
    llb_build_value *result =
        llb_build_value_make_successful_command_with_output_signature(
            infos, count, (uint64_t)Int64_val(Field(build_value, 1)));
    free(infos);
    return result;
  }
  default:
    return llb_build_value_make_invalid();
  }
}

static void collect_value_byte(void *context, uint8_t byte) {
  string_collector *collector = context;
  if (collector->count == 0)
    llbuild_string_collector_add(collector, NULL, 0);
  size_t length = collector->lengths[0];
  collector->items[0] = realloc(collector->items[0], length + 1);
  collector->items[0][length] = (char)byte;
  collector->lengths[0] = length + 1;
}

CAMLprim value llbuild_build_value_to_data(value build_value) {
  CAMLparam1(build_value);
  CAMLlocal1(result);
  llb_build_value *c_value = llbuild_c_build_value_of_caml(build_value);
  string_collector collector = {0};
  llb_build_value_get_value_data(c_value, &collector, collect_value_byte);
  llb_build_value_destroy(c_value);
  result = collector.count == 0
               ? caml_alloc_string(0)
               : llbuild_ocaml_string_of_bytes(collector.items[0], collector.lengths[0]);
  llbuild_string_collector_to_list(&collector);
  CAMLreturn(result);
}

CAMLprim value llbuild_build_value_of_data(value data) {
  CAMLparam1(data);
  CAMLlocal1(result);
  llb_data_t copy = llbuild_data_copy_of_string(data);
  llb_build_value *c_value = llb_build_value_make(&copy);
  llbuild_data_free(&copy);
  result = llbuild_ocaml_build_value_of_c(c_value);
  llb_build_value_destroy(c_value);
  CAMLreturn(result);
}

/* Database */

#define Database_val(block) ((llb_database_t *)Pointer_field(block))

static void database_finalize(value block) {
  llb_database_t *database = Database_val(block);
  if (database != NULL) {
    llb_database_destroy(database);
    Pointer_field(block) = NULL;
  }
}

static struct custom_operations database_operations = {
    "org.grain-lang.llbuild.database",
    database_finalize,
    custom_compare_default,
    custom_hash_default,
    custom_serialize_default,
    custom_deserialize_default,
    custom_compare_ext_default,
    custom_fixed_length_default,
};

static llb_database_t *live_database(value block) {
  llb_database_t *database = Database_val(block);
  if (database == NULL)
    caml_invalid_argument("Llbuild.Database: database is closed");
  return database;
}

static value error_of_data(llb_data_t *error) {
  CAMLparam0();
  CAMLlocal2(message, result);
  message = error->data == NULL ? caml_copy_string("unknown database error")
                                : llbuild_ocaml_string_of_data(error);
  free((void *)error->data);
  result = caml_alloc_small(1, 1);
  Field(result, 0) = message;
  CAMLreturn(result);
}

static value ok(value contents) {
  CAMLparam1(contents);
  CAMLlocal1(result);
  result = caml_alloc_small(1, 0);
  Field(result, 0) = contents;
  CAMLreturn(result);
}

CAMLprim value llbuild_database_open(value path, value schema_version) {
  CAMLparam2(path, schema_version);
  CAMLlocal1(block);
  char *c_path = llbuild_c_string_copy(path);
  llb_data_t error = {0, NULL};
  runtime_state previous = llbuild_runtime_state_enter_held();
  const llb_database_t *database =
      llb_database_open(c_path, (uint32_t)Long_val(schema_version), &error);
  llbuild_runtime_state_restore(previous);
  free(c_path);
  if (database == NULL)
    CAMLreturn(error_of_data(&error));
  block = caml_alloc_custom(&database_operations, sizeof(void *), 0, 1);
  Pointer_field(block) = (void *)database;
  CAMLreturn(ok(block));
}

CAMLprim value llbuild_database_close(value block) {
  database_finalize(block);
  return Val_unit;
}

CAMLprim value llbuild_database_epoch(value block) {
  CAMLparam1(block);
  llb_data_t error = {0, NULL};
  uint64_t epoch = llb_database_get_epoch(live_database(block), &error);
  if (error.data != NULL)
    CAMLreturn(error_of_data(&error));
  CAMLreturn(ok(Val_long(epoch)));
}

static value ocaml_rule_result(llb_database_result_t *result) {
  CAMLparam0();
  CAMLlocal5(record, value_data, signature, start, end);
  CAMLlocal1(dependencies);
  value_data = llbuild_ocaml_string_of_data(&result->value);
  signature = caml_copy_int64((int64_t)result->signature);
  start = caml_copy_double(result->start);
  end = caml_copy_double(result->end);
  dependencies = llbuild_ocaml_build_key_list_of_c(result->dependencies,
                                          result->dependencies_count);
  record = caml_alloc_tuple(7);
  Store_field(record, 0, value_data);
  Store_field(record, 1, signature);
  Store_field(record, 2, Val_long(result->computed_at));
  Store_field(record, 3, Val_long(result->built_at));
  Store_field(record, 4, start);
  Store_field(record, 5, end);
  Store_field(record, 6, dependencies);
  CAMLreturn(record);
}

CAMLprim value llbuild_database_lookup_rule_result(value block, value key) {
  CAMLparam2(block, key);
  CAMLlocal2(rule_result, found);
  llb_database_t *database = live_database(block);
  llb_build_key_t *c_key = llbuild_c_build_key_of_caml(key);
  llb_database_result_t result;
  memset(&result, 0, sizeof result);
  llb_data_t error = {0, NULL};
  bool stored =
      llb_database_lookup_rule_result(database, c_key, &result, &error);
  llb_build_key_destroy(c_key);
  if (stored && error.data == NULL)
    rule_result = ocaml_rule_result(&result);
  llb_database_destroy_result(&result);
  if (error.data != NULL)
    CAMLreturn(error_of_data(&error));
  found = stored ? llbuild_ocaml_option_some(rule_result) : Val_none;
  CAMLreturn(ok(found));
}

static value fetch(value block, bool with_results) {
  CAMLparam1(block);
  CAMLlocal5(list, cell, key, entry, rule_result);
  llb_database_t *database = live_database(block);
  llb_database_fetch_result_t *fetched = NULL;
  llb_data_t error = {0, NULL};
  bool success =
      with_results
          ? llb_database_get_keys_and_results(database, &fetched, &error)
          : llb_database_get_keys(database, &fetched, &error);
  if (error.data != NULL || !success || fetched == NULL) {
    if (fetched != NULL)
      llb_database_destroy_fetch_result(fetched);
    CAMLreturn(error_of_data(&error));
  }
  bool has_results = llb_database_fetch_result_contains_rule_results(fetched);
  uint64_t count = llb_database_fetch_result_get_count(fetched);
  list = Val_emptylist;
  for (uint64_t index = count; index > 0; index--) {
    int32_t position = (int32_t)(index - 1);
    key = llbuild_ocaml_build_key_of_c(
        llb_database_fetch_result_get_key_at_index(fetched, position));
    if (with_results && has_results) {
      llb_database_result_t *result =
          llb_database_fetch_result_get_result_at_index(fetched, position);
      rule_result = ocaml_rule_result(result);
      entry = caml_alloc_tuple(2);
      Store_field(entry, 0, key);
      Store_field(entry, 1, rule_result);
    } else {
      entry = key;
    }
    cell = caml_alloc_small(2, 0);
    Field(cell, 0) = entry;
    Field(cell, 1) = list;
    list = cell;
  }
  if (has_results) {
    for (uint64_t index = 0; index < count; index++)
      llb_database_destroy_result(
          llb_database_fetch_result_get_result_at_index(fetched, (int32_t)index));
  }
  llb_database_destroy_fetch_result(fetched);
  CAMLreturn(ok(list));
}

CAMLprim value llbuild_database_keys(value block) { return fetch(block, false); }

CAMLprim value llbuild_database_keys_and_results(value block) {
  return fetch(block, true);
}
