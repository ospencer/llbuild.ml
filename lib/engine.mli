(** The llbuild core engine: a generic, incremental computation engine over keys
    and values that are arbitrary strings.

    A client supplies a function from keys to rules. Each rule creates a task
    when it must run; the task requests the values of other keys as inputs and
    completes with its own value. With a database attached, the engine remembers
    values across builds and only reruns rules whose inputs changed or whose
    stored value the rule declares invalid.

    All callbacks of an engine run on the thread that called build, while the
    OCaml runtime lock is held. Other threads may run while the engine waits for
    a task, so a task can complete from another thread.

    An exception raised by any callback stops the build: the engine skips the
    remaining callbacks, finishes as quickly as it can, and build re-raises the
    exception with its backtrace. Values completed on behalf of skipped tasks
    are never treated as up to date, even when saved in a database. *)

module Rule_status : sig
  type t =
    | Scanning  (** The rule is being checked to see if it must run. *)
    | Up_to_date  (** The rule is up to date and does not need to run. *)
    | Complete  (** The rule ran and is now complete. *)
end

module Task_interface : sig
  type t
  (** A handle to a running task, valid until the task completes. *)

  val request : t -> key:string -> input_id:int -> unit
  (** Requests the value of another key as an input of the task. The value
      arrives through the task's provide_value callback, tagged with the given
      input identifier.

      @param task_interface: The requesting task
      @param key: The key whose value is needed
      @param input_id: An identifier for the input, chosen by the task
      @raise Invalid_argument: When the task has already completed *)

  val must_follow : t -> string -> unit
  (** Declares that the task must run after the given key is computed, without
      depending on its value.

      @raise Invalid_argument: When the task has already completed *)

  val discovered_dependency : t -> string -> unit
  (** Records a dependency discovered while the task ran. It is not provided to
      the task, but a change to it makes the rule run in later builds.

      @raise Invalid_argument: When the task has already completed *)

  val complete : ?force_change:bool -> t -> string -> unit
  (** Completes the task with its value. May be called from any thread, but only
      once, and only after inputs_available has been called.

      @param force_change:
        Whether to report the value as changed even when it equals the previous
        one; the llbuild C API currently ignores this
      @param task_interface: The task to complete
      @param value: The value of the task's key
      @raise Invalid_argument: When the task has already completed *)
end

module Task : sig
  type t = {
    start : Task_interface.t -> unit;
        (** Called first; the usual place to request inputs. *)
    provide_value : Task_interface.t -> input_id:int -> string -> unit;
        (** Called with the value of each requested input. *)
    inputs_available : Task_interface.t -> unit;
        (** Called once every requested input has been provided. The task must
            eventually complete, here or later from any thread. *)
  }

  val make :
    ?start:(Task_interface.t -> unit) ->
    ?provide_value:(Task_interface.t -> input_id:int -> string -> unit) ->
    (Task_interface.t -> unit) ->
    t
  (** Creates a task from its inputs_available callback, with start and
      provide_value doing nothing unless given. *)
end

module Rule : sig
  type t = {
    create_task : unit -> Task.t;  (** Creates a task to compute the rule. *)
    is_result_valid : (string -> bool) option;
        (** Checks whether a previously computed value is still valid. When
            absent, every previous value is valid. *)
    update_status : (Rule_status.t -> unit) option;
        (** Observes changes in the rule's status. *)
  }

  val make :
    ?is_result_valid:(string -> bool) ->
    ?update_status:(Rule_status.t -> unit) ->
    (unit -> Task.t) ->
    t
  (** Creates a rule from its task constructor. *)
end

module Build_failure : sig
  type t = {
    errors : string list;  (** The errors the engine reported, in order. *)
    cycle : string list option;
        (** The keys forming a cycle, when one stopped the build, starting from
            the requested key and ending with the first key that repeats. *)
  }
end

type t

val create : (string -> Rule.t) -> t
(** Creates an engine.

    @param lookup_rule:
      Called once per key, the first time the key is needed, to get the rule
      computing it
    @return The engine, which must be destroyed *)

val destroy : t -> unit
(** Destroys an engine and releases every callback it holds. Destroying it again
    has no effect.

    @raise Invalid_argument: When a build is running *)

val with_engine : (string -> Rule.t) -> (t -> 'a) -> 'a
(** Creates an engine, applies the given function to it, and destroys it
    afterwards, even if the function raises. *)

val attach_database :
  t -> path:string -> schema_version:int -> (unit, string) result
(** Attaches a database for incremental builds. It must be attached before the
    first build. A database with a different schema version is recreated.

    @param engine: The engine
    @param path: The path of the database file, created if missing
    @param schema_version: The client's schema version
    @return Ok, or an error message
    @raise Invalid_argument: When the engine has been destroyed *)

val build : t -> string -> (string, Build_failure.t) result
(** Builds the given key, running whatever rules it needs, and blocks until the
    build finishes. The OCaml runtime lock is released while the engine runs.

    @param engine: The engine
    @param key: The key to build
    @return The key's value, or what stopped the build
    @raise Invalid_argument:
      When the engine has been destroyed or is already building
    @raise exn: Whatever exception a callback raised during the build *)
