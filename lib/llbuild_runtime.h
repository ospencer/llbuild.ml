#ifndef LLBUILD_OCAML_RUNTIME_H
#define LLBUILD_OCAML_RUNTIME_H

#define CAML_NAME_SPACE
#include <caml/alloc.h>
#include <caml/callback.h>
#include <caml/custom.h>
#include <caml/fail.h>
#include <caml/memory.h>
#include <caml/mlvalues.h>
#include <caml/signals.h>
#include <caml/threads.h>

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "llbuild.h"

/*
 * Every llbuild callback lands in a trampoline that brings the calling thread
 * into the OCaml runtime first. A thread is in one of three states with
 * respect to the runtime:
 *
 *   held      an OCaml thread inside one of our stubs, holding the runtime
 *   released  an OCaml thread inside one of our stubs that released the
 *             runtime to let llbuild block
 *   unknown   a thread llbuild created (an execution lane, a process waiter),
 *             which has to be registered with the runtime before entering it
 *
 * Stubs record the state in a thread-local before calling into llbuild, so a
 * trampoline knows whether to do nothing, reacquire the runtime, or register
 * the thread and then acquire it. Data handed to llbuild is always copied off
 * the OCaml heap, since a nested callback can run the GC.
 */
typedef enum {
  RUNTIME_UNKNOWN = 0,
  RUNTIME_HELD,
  RUNTIME_RELEASED,
} runtime_state;

typedef struct {
  runtime_state previous;
  bool registered;
} callback_entry;

/*
 * The owner of a set of callbacks: an engine or a build system. The first
 * OCaml exception raised by any of its callbacks is kept here, paired with
 * its backtrace, until the blocking call returns and re-raises it.
 */
typedef struct owner {
  value failure;
  atomic_bool failed;
  atomic_bool cancel_pending;
  atomic_bool cancellable;
  void (*cancel)(struct owner *owner);
} owner;

runtime_state llbuild_runtime_state_enter_held(void);
void llbuild_runtime_state_restore(runtime_state previous);
runtime_state llbuild_release_runtime(void);
void llbuild_reacquire_runtime(runtime_state previous);

callback_entry llbuild_enter_callback(void);
void llbuild_leave_callback(owner *owner, callback_entry entry);

void llbuild_owner_initialize(owner *owner, void (*cancel)(struct owner *owner));
void llbuild_owner_finalize(owner *owner);
bool llbuild_owner_has_failed(owner *owner);
void llbuild_owner_record_failure(owner *owner, value exception);
value llbuild_owner_take_failure(owner *owner);

value llbuild_ocaml_string_of_data(const llb_data_t *data);
value llbuild_ocaml_string_of_bytes(const void *bytes, size_t length);
llb_data_t llbuild_data_copy_of_string(value string);
void llbuild_data_free(llb_data_t *data);
char *llbuild_c_string_copy(value string);

typedef struct {
  size_t count;
  llb_data_t *items;
} data_array;

data_array llbuild_data_array_of_string_list(value list);
void llbuild_data_array_free(data_array *array);

typedef struct {
  size_t count;
  char **items;
} c_string_array;

c_string_array llbuild_c_string_array_of_list(value list);
void llbuild_c_string_array_free(c_string_array *array);

typedef struct {
  size_t count;
  size_t capacity;
  char **items;
  size_t *lengths;
} string_collector;

void llbuild_string_collector_add(string_collector *collector, const void *bytes,
                          size_t length);
void llbuild_string_collector_iterate(void *context, llb_data_t data);
value llbuild_string_collector_to_list(string_collector *collector);

value llbuild_ocaml_tagged(int tag, value contents);
value llbuild_ocaml_option_some(value contents);
size_t llbuild_list_length(value list);

value llbuild_ocaml_file_info_of_fs(const llb_fs_file_info_t *info);
llb_fs_file_info_t llbuild_fs_file_info_of_caml(value info);
value llbuild_ocaml_file_info_of_build_value(llb_build_value_file_info_t info);
llb_build_value_file_info_t llbuild_build_value_file_info_of_caml(value info);

value llbuild_ocaml_build_key_of_c(llb_build_key_t *key);
llb_build_key_t *llbuild_c_build_key_of_caml(value key);
value llbuild_ocaml_build_key_list_of_c(llb_build_key_t **keys, uint64_t count);
value llbuild_ocaml_build_value_of_c(llb_build_value *build_value);
llb_build_value *llbuild_c_build_value_of_caml(value build_value);

#define Pointer_field(block) (*((void **)Data_custom_val(block)))

#endif
