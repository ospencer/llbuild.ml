#include "llbuild_runtime.h"

CAMLprim value llbuild_version(value unit) {
  return caml_copy_string(llb_get_full_version_string());
}

CAMLprim value llbuild_api_version(value unit) {
  return Val_int(llb_get_api_version());
}

CAMLprim value llbuild_enable_tracing(value unit) {
  llb_enable_tracing();
  return Val_unit;
}

CAMLprim value llbuild_disable_tracing(value unit) {
  llb_disable_tracing();
  return Val_unit;
}

CAMLprim value llbuild_get_quality_of_service(value unit) {
  return Val_int(llb_get_quality_of_service());
}

CAMLprim value llbuild_set_quality_of_service(value level) {
  llb_set_quality_of_service((llb_quality_of_service_t)Int_val(level));
  return Val_unit;
}

CAMLprim value llbuild_diagnostic_kind_name(value kind) {
  return caml_copy_string(llb_buildsystem_diagnostic_kind_get_name(
      (llb_buildsystem_diagnostic_kind_t)Int_val(kind)));
}
