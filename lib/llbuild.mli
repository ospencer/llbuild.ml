(** OCaml bindings to llbuild, a low-level build system.

    Engine is llbuild's core: an incremental computation engine over string keys
    and values. Build_system sits on top of it, running commands over files
    described by a manifest or built in memory, with custom tools and commands
    written in OCaml.

    Callbacks run inside the OCaml runtime no matter which thread llbuild calls
    them from, and an exception raised by one stops the build and is re-raised
    by the call that started it. *)

module File_info = File_info
module Build_key = Build_key
module Build_value = Build_value
module Database = Database
module Engine = Engine
module Build_system = Build_system
module Ninja = Ninja
module Quality_of_service = Quality_of_service

val version : unit -> string
(** Gets llbuild's full version string. *)

val api_version : unit -> int
(** Gets the version of llbuild's C API these bindings were built against. *)

module Tracing : sig
  val enable : unit -> unit
  (** Enables llbuild's signpost tracing, where the platform supports it. *)

  val disable : unit -> unit
  (** Disables llbuild's signpost tracing. *)
end
