(** Quality of service levels for the work llbuild schedules. *)

type t =
  | Default
      (** What the system would use without advice, comparable to make or ninja.
      *)
  | User_initiated  (** High priority work the user is waiting on. *)
  | Utility  (** Batch work performed on behalf of the user. *)
  | Background  (** Work that is not directly visible to the user. *)

val get : unit -> t
(** Gets the global quality of service used when an invocation does not set one.
*)

val set : t -> unit
(** Sets the global quality of service used when an invocation does not set one.
*)
