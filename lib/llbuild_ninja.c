#include "llbuild_runtime.h"

#include <stdlib.h>

static value ocaml_string_of_ref(llb_string_ref_t string) {
  return llbuild_ocaml_string_of_bytes(string.data, string.length);
}

static value ocaml_string_list_of_refs(const llb_string_ref_t *strings,
                                      uint64_t count) {
  CAMLparam0();
  CAMLlocal3(list, cell, string);
  list = Val_emptylist;
  for (uint64_t index = count; index > 0; index--) {
    string = ocaml_string_of_ref(strings[index - 1]);
    cell = caml_alloc_small(2, 0);
    Field(cell, 0) = string;
    Field(cell, 1) = list;
    list = cell;
  }
  CAMLreturn(list);
}

static value ocaml_variables(const llb_ninja_variable_t *variables,
                            uint64_t count) {
  CAMLparam0();
  CAMLlocal5(list, cell, pair, key, variable_value);
  list = Val_emptylist;
  for (uint64_t index = count; index > 0; index--) {
    key = ocaml_string_of_ref(variables[index - 1].key);
    variable_value = ocaml_string_of_ref(variables[index - 1].value);
    pair = caml_alloc_tuple(2);
    Store_field(pair, 0, key);
    Store_field(pair, 1, variable_value);
    cell = caml_alloc_small(2, 0);
    Field(cell, 0) = pair;
    Field(cell, 1) = list;
    list = cell;
  }
  CAMLreturn(list);
}

static value ocaml_rule(const llb_ninja_rule_t *rule) {
  CAMLparam0();
  CAMLlocal3(record, name, variables);
  name = ocaml_string_of_ref(rule->name);
  variables = ocaml_variables(rule->variables, rule->num_variables);
  record = caml_alloc_tuple(2);
  Store_field(record, 0, name);
  Store_field(record, 1, variables);
  CAMLreturn(record);
}

static value ocaml_statement(const llb_ninja_build_statement_t *statement) {
  CAMLparam0();
  CAMLlocal2(record, field);
  record = caml_alloc_tuple(10);
  field = ocaml_rule(statement->rule);
  Store_field(record, 0, field);
  field = ocaml_string_of_ref(statement->command);
  Store_field(record, 1, field);
  field = ocaml_string_of_ref(statement->description);
  Store_field(record, 2, field);
  field = ocaml_string_list_of_refs(statement->explicit_inputs,
                                   statement->num_explicit_inputs);
  Store_field(record, 3, field);
  field = ocaml_string_list_of_refs(statement->implicit_inputs,
                                   statement->num_implicit_inputs);
  Store_field(record, 4, field);
  field = ocaml_string_list_of_refs(statement->order_only_inputs,
                                   statement->num_order_only_inputs);
  Store_field(record, 5, field);
  field = ocaml_string_list_of_refs(statement->outputs, statement->num_outputs);
  Store_field(record, 6, field);
  field = ocaml_variables(statement->variables, statement->num_variables);
  Store_field(record, 7, field);
  Store_field(record, 8, Val_bool(statement->generator));
  Store_field(record, 9, Val_bool(statement->restat));
  CAMLreturn(record);
}

CAMLprim value llbuild_ninja_load(value filename, value working_directory) {
  CAMLparam2(filename, working_directory);
  CAMLlocal5(result, manifest, statements, cell, statement);
  CAMLlocal2(default_targets, message);
  char *c_filename = llbuild_c_string_copy(filename);
  char *c_working_directory = llbuild_c_string_copy(working_directory);
  runtime_state previous = llbuild_release_runtime();
  llb_ninja_manifest_t loaded =
      llb_manifest_fs_load(c_filename, c_working_directory);
  llbuild_reacquire_runtime(previous);
  free(c_filename);
  free(c_working_directory);
  if (loaded.error.length > 0) {
    message = ocaml_string_of_ref(loaded.error);
    llb_manifest_destroy(&loaded);
    result = caml_alloc_small(1, 1);
    Field(result, 0) = message;
    CAMLreturn(result);
  }
  statements = Val_emptylist;
  for (uint64_t index = loaded.num_statements; index > 0; index--) {
    statement = ocaml_statement(&loaded.statements[index - 1]);
    cell = caml_alloc_small(2, 0);
    Field(cell, 0) = statement;
    Field(cell, 1) = statements;
    statements = cell;
  }
  default_targets = ocaml_string_list_of_refs(loaded.default_targets,
                                             loaded.num_default_targets);
  llb_manifest_destroy(&loaded);
  manifest = caml_alloc_tuple(2);
  Store_field(manifest, 0, statements);
  Store_field(manifest, 1, default_targets);
  result = caml_alloc_small(1, 0);
  Field(result, 0) = manifest;
  CAMLreturn(result);
}
