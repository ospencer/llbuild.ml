(** The llbuild build system: commands over files, with incremental rebuilds.

    A build system gets its description either from an llbuild manifest file
    (create_from_file) or from a function that populates it in memory (create).
    Descriptions name tools; llbuild provides built-in tools such as shell,
    phony, mkdir and symlink, and a client adds its own through the delegate's
    lookup_tool, whose commands run OCaml code.

    Threading: llbuild runs commands on its own execution lanes, so delegate and
    command callbacks arrive on several threads, possibly at the same time. Each
    callback runs with the OCaml runtime lock held, which makes it safe to touch
    OCaml values, but callbacks from different threads can interleave at
    allocation points like any OCaml threads. On OCaml 5, callbacks from
    llbuild's own threads run in the first domain, whichever domain started the
    build.

    Exceptions: when a callback raises, the build system records the exception,
    skips the remaining callbacks, and cancels the build if one is running; the
    call that started the work (initialize, build or build_node) then re-raises
    it with its backtrace. *)

module Command : sig
  type t
  (** A command of the build description, valid until the build system is
      destroyed. *)

  val name : t -> string
  val should_show_status : t -> bool

  val description : t -> string
  (** Gets the short description of a command, as shown in status output. *)

  val verbose_description : t -> string
  (** Gets the verbose description of a command, such as its full command line.
  *)

  val equal : t -> t -> bool
  val compare : t -> t -> int
  val hash : t -> int
end

module Process : sig
  type t
  (** A process launched by a command, unique from its start notification until
      its finish notification. *)

  val equal : t -> t -> bool
  val compare : t -> t -> int
  val hash : t -> int
end

module Command_result : sig
  type t = Succeeded | Failed | Cancelled | Skipped
end

module Command_status : sig
  type t =
    | Scanning
        (** The command is being checked to see if it must run. Always followed
            by Up_to_date or Complete. *)
    | Up_to_date  (** The command is up to date and does not need to run. *)
    | Complete  (** The command ran and is now complete. *)
end

module Discovered_dependency_kind : sig
  type t = Input | Missing | Output
end

module Diagnostic_kind : sig
  type t = Note | Warning | Error

  val name : t -> string
  (** Gets the name llbuild uses for a diagnostic kind, such as "error". *)
end

module Diagnostic : sig
  type t = {
    kind : Diagnostic_kind.t;
    filename : string option;
    line : int option;
    column : int option;
    message : string;
  }
end

module Cycle_action : sig
  type t =
    | Force_build  (** A rule in the cycle will be forced to build. *)
    | Supply_prior_value
        (** A rule's previous value will be given to a rule downstream. *)
end

module Rule_run_reason : sig
  type t =
    | Never_built
    | Signature_changed
    | Invalid_value
    | Input_rebuilt of Build_key.t  (** The input that was rebuilt. *)
    | Forced
end

module Scheduler_algorithm : sig
  type t =
    | Command_name_priority  (** A priority queue ordered by command name. *)
    | Fifo  (** First in, first out. *)
end

module File_system_mode : sig
  type t =
    | Full  (** Compare full file status, including device and inode. *)
    | Device_agnostic  (** Ignore device and inode changes. *)
    | Checksum_only  (** Compare file contents by checksum only. *)
end

module Exit_status : sig
  type t =
    | Unavailable  (** The process could not be started. *)
    | Exited of int  (** The exit code. *)
    | Signaled of int  (** The number of the signal that terminated it. *)
end

module Process_result : sig
  type t = {
    result : Command_result.t;
    exit_status : Exit_status.t;
    user_time_microseconds : int;
    system_time_microseconds : int;
    max_rss_bytes : int;
    pid : int option;  (** None when the process could not be created. *)
  }
end

module Attribute : sig
  type t =
    | String of string
    | List of string list
    | Map of (string * string) list
end

module Command_interface : sig
  type t
  (** Access to the build system from inside a command's callback. It is only
      valid during the callback it was passed to, except for a detached command,
      where it stays valid until the command completes. *)

  val request : t -> key:Build_key.t -> input_id:int -> unit
  (** Requests the value of a key as an input of the command. The value arrives
      through the command's provide_value, tagged with the input identifier.

      @raise Invalid_argument: When the interface is no longer valid *)

  val request_single_use : t -> key:Build_key.t -> input_id:int -> unit
  (** Requests an input for this build only. It behaves like request, but is not
      recorded as a dependency, so a later change to it does not make the
      command rerun.

      @raise Invalid_argument: When the interface is no longer valid *)

  val discovered_dependency : t -> Build_key.t -> unit
  (** Records a dependency the command discovered while it ran.

      @raise Invalid_argument: When the interface is no longer valid *)

  val file_info : t -> string -> File_info.t
  (** Gets file information through the build system's file system, which is the
      delegate's file_system when it has one.

      @raise Invalid_argument: When the interface is no longer valid *)

  val spawn :
    t ->
    ?environment:(string * string) list ->
    ?working_directory:string ->
    ?can_safely_interrupt:bool ->
    ?on_started:(int -> unit) ->
    ?on_error:(string -> unit) ->
    ?on_output:(string -> unit) ->
    string list ->
    Process_result.t
  (** Runs a process on the command's execution lane and blocks until it exits.
      The OCaml runtime lock is released while it runs. Cancelling the build
      interrupts the process.

      @param environment: Variables added to the build's base environment
      @param working_directory:
        The directory to run in, defaulting to the current one
      @param can_safely_interrupt:
        Whether the process may be interrupted on cancellation, defaulting to
        true
      @param on_started: Called with the process identifier once it starts
      @param on_error:
        Called with a message if llbuild cannot manage the process
      @param on_output:
        Called with chunks of the process's merged standard output and error
      @param arguments: The program and its arguments
      @return How the process finished
      @raise Invalid_argument:
        When the interface is no longer valid, or was not given to an execution
        callback *)
end

module Execution_result : sig
  type t = {
    result : Command_result.t;
    value : Build_value.t option;
        (** A custom value for a successful command. Without one, llbuild
            computes the value from the command's outputs. Ignored unless the
            result is Succeeded. *)
  }

  val of_command_result : Command_result.t -> t
  val succeeded : t
  val failed : t
  val cancelled : t
  val skipped : t

  val succeeded_with_value : Build_value.t -> t
  (** Creates a successful result carrying a custom value. A command that
      returns custom values should also give is_result_valid. *)
end

module Completion : sig
  type t
  (** The completion handle of a detached command. *)

  val complete : t -> Execution_result.t -> unit
  (** Completes a detached command. May be called from any OCaml thread, exactly
      once. A command that is never completed stalls the build.

      @raise Invalid_argument: When the command has already completed *)
end

module External_command : sig
  type execution =
    | Blocking of (Command.t -> Command_interface.t -> Execution_result.t)
        (** Runs on an execution lane, occupying it until it returns. *)
    | Detached of {
        start : Command.t -> Command_interface.t -> Completion.t -> unit;
            (** Starts the work, which completes later through the completion,
                from any thread. *)
        cancel : (Command.t -> unit) option;
            (** Asks running work to stop when the build is cancelled. *)
      }  (** Runs without holding an execution lane. *)

  type t = {
    attributes : (string * Attribute.t) list;
        (** Attributes configuring the command, as in a manifest: deps,
            deps-style, working-directory, outputs and
            repair-via-ownership-analysis. *)
    signature : (Command.t -> string) option;
        (** State that is not visible to llbuild but should make the command
            rerun when it changes. *)
    start : Command.t -> Command_interface.t -> unit;
        (** Called before the command runs; the place to request inputs. *)
    provide_value :
      Command.t -> Command_interface.t -> input_id:int -> Build_value.t -> unit;
        (** Called with the value of each requested input. *)
    execution : execution;
    is_result_valid :
      (Command.t -> Build_value.t -> default:(unit -> bool) -> bool) option;
        (** Decides whether a previous value is still valid. The default
            function runs llbuild's own check, which compares the outputs. *)
  }

  val make :
    ?attributes:(string * Attribute.t) list ->
    ?signature:(Command.t -> string) ->
    ?start:(Command.t -> Command_interface.t -> unit) ->
    ?provide_value:
      (Command.t ->
      Command_interface.t ->
      input_id:int ->
      Build_value.t ->
      unit) ->
    ?is_result_valid:
      (Command.t -> Build_value.t -> default:(unit -> bool) -> bool) ->
    execution ->
    t
  (** Creates an external command from its execution, with start and
      provide_value doing nothing unless given. *)
end

module Tool : sig
  type t = {
    create_command : string -> External_command.t option;
        (** Creates the command with the given name, or declines. *)
    create_custom_command : (Build_key.t -> External_command.t option) option;
        (** Creates a command for a Build_key.Custom_task key. *)
  }

  val make :
    ?create_custom_command:(Build_key.t -> External_command.t option) ->
    (string -> External_command.t option) ->
    t
end

module File_system : sig
  type t = {
    create_directory : string -> bool;
        (** Creates a directory if it does not exist. Returns true on success,
            including when it already existed. *)
    get_file_contents : string -> string option;
    remove : string -> bool;
    get_file_info : string -> File_info.t;
        (** Returns File_info.missing for a file that does not exist. *)
    get_link_info : string -> File_info.t;
        (** Like get_file_info, without following symbolic links. *)
    create_symlink : source:string -> target:string -> bool;
  }
end

type delegate = {
  file_system : File_system.t option;
      (** A replacement for the local file system, for virtualization or
          testing. *)
  lookup_tool : string -> Tool.t option;
      (** Returns the tool with the given name, or None to fall back to
          llbuild's built-in tools. Called at most once per tool name. *)
  handle_diagnostic : Diagnostic.t -> unit;
  had_command_failure : (unit -> unit) option;
      (** Called when a command fails. When absent, the build is cancelled after
          the first failure. *)
  command_status_changed : Command.t -> Command_status.t -> unit;
  command_preparing : Command.t -> unit;
  should_command_start : (Command.t -> bool) option;
      (** Lets the client skip a command without skipping its dependents. When
          absent, every command starts. *)
  command_started : Command.t -> unit;
  command_finished : Command.t -> Command_result.t -> unit;
  command_found_discovered_dependency :
    Command.t -> path:string -> Discovered_dependency_kind.t -> unit;
  command_had_error : Command.t -> string -> unit;
  command_had_note : Command.t -> string -> unit;
  command_had_warning : Command.t -> string -> unit;
  command_cannot_build_output_due_to_missing_inputs :
    Command.t -> output:Build_key.t option -> inputs:Build_key.t list -> unit;
  choose_command_from_multiple_producers :
    (output:Build_key.t -> Command.t list -> Command.t option) option;
      (** Picks which command produces a node that several commands produce.
          When absent, or when it returns None, the node fails. *)
  cannot_build_node_due_to_multiple_producers :
    output:Build_key.t -> Command.t list -> unit;
  command_process_started : Command.t -> Process.t -> unit;
  command_process_had_error : Command.t -> Process.t -> string -> unit;
  command_process_had_output : Command.t -> Process.t -> string -> unit;
  command_process_finished : Command.t -> Process.t -> Process_result.t -> unit;
  determined_rule_needs_to_run : Build_key.t -> Rule_run_reason.t -> unit;
  cycle_detected : Build_key.t list -> unit;
      (** Called with the rules forming a cycle, starting from the requested
          rule and ending with the first rule that repeats. *)
  should_resolve_cycle :
    (Build_key.t list -> candidate:Build_key.t -> Cycle_action.t -> bool) option;
      (** Decides whether llbuild should try to break a cycle by applying the
          action to the candidate. When absent, cycles fail the build. *)
}

val default_delegate : delegate
(** A delegate that looks up no tools, ignores every notification, and leaves
    every optional behavior to llbuild. Start from it with
    [{ default_delegate with ... }]. *)

module Description : sig
  type t
  (** A build description under construction, valid only during the populate
      function given to create. *)

  type error =
    | Unknown_target of string
    | Unknown_tool of string  (** No tool has the name, or it declined. *)
    | Unknown_environment_base of string
    | Duplicate_environment_base of string
    | Invalid_attribute of string
        (** The node or command rejected the attribute with this name; the
            reason is reported through handle_diagnostic. *)

  val set_file_system_mode : t -> File_system_mode.t -> unit
  (** Sets how the build system compares files, like a manifest's
      client.file-system property. A client switching from a manifest that sets
      it must set the same mode here. *)

  val add_target : t -> name:string -> nodes:string list -> unit
  (** Declares a target building the given nodes. *)

  val set_default_target : t -> string -> (unit, error) result
  (** Sets the target built when none is named. It must already have been added.
  *)

  val set_node_attribute :
    t -> node:string -> name:string -> Attribute.t -> (unit, error) result
  (** Sets an attribute of a node, such as is-directory or is-virtual, declaring
      the node if this is its first mention. *)

  val add_environment_base :
    t -> name:string -> (string * string) list -> (unit, error) result
  (** Declares a shared environment that commands can start from. A command
      based on it keeps its order, with its own env attribute overriding
      individual keys in place, so factoring an environment into a base leaves
      the command's signature unchanged. *)

  val add_command :
    t ->
    name:string ->
    tool:string ->
    ?inputs:string list ->
    ?outputs:string list ->
    ?description:string ->
    ?environment_base:string ->
    ?attributes:(string * Attribute.t) list ->
    unit ->
    (unit, error) result
  (** Adds a command, configured the way a manifest entry with the same fields
      would be, so that its signature matches the manifest's.

      @param name: The command's unique name
      @param tool:
        The tool that creates the command, built in or from lookup_tool
      @param inputs: The nodes the command reads
      @param outputs: The nodes the command produces
      @param description: The short description shown in status output
      @param environment_base:
        A base environment declared with add_environment_base
      @param attributes:
        Tool-specific attributes, such as args for the shell tool
      @return
        Ok once the command is added, or the first configuration error, in which
        case the command is discarded *)

  val set_perform_ownership_analysis : t -> bool -> unit
  (** Requests ownership analysis when the description is finalized, like a
      manifest's perform-ownership-analysis property. *)
end

type t

val create :
  ?database_path:string ->
  ?trace_file_path:string ->
  ?environment:(string * string) list ->
  ?show_verbose_status:bool ->
  ?serial:bool ->
  ?scheduler_algorithm:Scheduler_algorithm.t ->
  ?scheduler_lanes:int ->
  ?quality_of_service:Quality_of_service.t ->
  ?origin:string ->
  delegate:delegate ->
  (Description.t -> unit) ->
  t
(** Creates a build system whose description is built in memory. The populate
    function runs once, during initialization; an exception from it fails
    initialization and is re-raised.

    @param database_path:
      The build database, for incremental builds; relative paths are resolved
      against the current directory
    @param trace_file_path: Where to write a build trace
    @param environment:
      The base environment of spawned processes, defaulting to this process's
      environment
    @param show_verbose_status: Whether to show verbose status
    @param serial: Whether to run one command at a time
    @param scheduler_algorithm: How ready commands are ordered
    @param scheduler_lanes:
      The number of execution lanes, defaulting to the number of processors
    @param quality_of_service:
      The quality of service for this build, defaulting to the global one
    @param origin:
      The name diagnostics about the description are reported against
    @param delegate: The client's callbacks
    @param populate: Builds the description
    @return The build system, which must be destroyed *)

val create_from_file :
  ?database_path:string ->
  ?trace_file_path:string ->
  ?environment:(string * string) list ->
  ?show_verbose_status:bool ->
  ?serial:bool ->
  ?scheduler_algorithm:Scheduler_algorithm.t ->
  ?scheduler_lanes:int ->
  ?quality_of_service:Quality_of_service.t ->
  delegate:delegate ->
  string ->
  t
(** Creates a build system whose description is parsed from an llbuild manifest.
    The parameters are those of create; a relative database path is resolved
    against the current directory here too. *)

val destroy : t -> unit
(** Destroys a build system, its tools and its commands. Destroying it again has
    no effect.

    @raise Invalid_argument: When a build is running *)

val with_build_system : t -> (t -> 'a) -> 'a
(** Applies a function to a build system and destroys the build system
    afterwards, even if the function raises. *)

val initialize : t -> bool
(** Loads the description and attaches the database. Building does this on its
    own; calling it first separates the cost, or reports a bad description
    before any build starts. Later calls return the first result.

    @return
      Whether initialization succeeded; the build system cannot be used if it
      did not
    @raise Invalid_argument:
      When the build system has been destroyed or is already building
    @raise exn: Whatever exception a callback raised *)

val build : ?target:string -> t -> bool
(** Builds a target and blocks until the build finishes. The OCaml runtime lock
    is released while llbuild runs, so other threads, and cancel, keep working.

    @param target:
      The target to build, defaulting to the description's default target
    @return
      Whether the build succeeded: no command failed, no error was reported, and
      the build was not cancelled
    @raise Invalid_argument:
      When the build system has been destroyed or is already building
    @raise exn: Whatever exception a callback raised during the build *)

val build_node : t -> string -> bool
(** Builds a single node, as build does a target. *)

val cancel : t -> unit
(** Cancels the running build, if any: no new commands start, and running
    processes are interrupted. May be called from any thread, including from a
    callback. *)
