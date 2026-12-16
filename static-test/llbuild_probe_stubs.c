#include <stdlib.h>
#include <string.h>

#include <caml/alloc.h>
#include <caml/fail.h>
#include <caml/memory.h>
#include <caml/mlvalues.h>

#include "llbuild.h"

static const uint32_t schema_version = 1;

value llbuild_probe_full_version(value unit) {
  return caml_copy_string(llb_get_full_version_string());
}

value llbuild_probe_api_version(value unit) {
  return Val_int(llb_get_api_version());
}

static char *create_database(const char *path) {
  llb_buildengine_delegate_t delegate;
  memset(&delegate, 0, sizeof delegate);
  llb_buildengine_t *engine = llb_buildengine_create(delegate);
  llb_data_t path_data = {strlen(path), (const uint8_t *)path};
  char *error = NULL;
  bool attached =
      llb_buildengine_attach_db(engine, &path_data, schema_version, &error);
  llb_buildengine_destroy(engine);
  if (attached) {
    free(error);
    return NULL;
  }
  return error;
}

value llbuild_probe_database_epoch(value path) {
  CAMLparam1(path);
  CAMLlocal1(message);
  char *database_path = caml_stat_strdup(String_val(path));
  char *creation_error = create_database(database_path);
  if (creation_error != NULL) {
    caml_stat_free(database_path);
    message = caml_copy_string(creation_error);
    free(creation_error);
    caml_failwith_value(message);
  }
  llb_data_t open_error = {0, NULL};
  llb_database_t *database = (llb_database_t *)llb_database_open(
      database_path, schema_version, &open_error);
  caml_stat_free(database_path);
  if (database == NULL) {
    message = caml_alloc_initialized_string(open_error.length,
                                            (const char *)open_error.data);
    free((void *)open_error.data);
    caml_failwith_value(message);
  }
  uint64_t epoch = llb_database_get_epoch(database, NULL);
  llb_database_destroy(database);
  CAMLreturn(caml_copy_int64(epoch));
}
