module Command = struct
  type t = nativeint

  external name : t -> string = "llbuild_command_name"
  external should_show_status : t -> bool = "llbuild_command_should_show_status"
  external description : t -> string = "llbuild_command_description"

  external verbose_description : t -> string
    = "llbuild_command_verbose_description"

  let equal = Nativeint.equal
  let compare = Nativeint.compare
  let hash = Hashtbl.hash
end

module Process = struct
  type t = int

  let equal = Int.equal
  let compare = Int.compare
  let hash = Hashtbl.hash
end

module Command_result = struct
  type t = Succeeded | Failed | Cancelled | Skipped
end

module Command_status = struct
  type t = Scanning | Up_to_date | Complete
end

module Discovered_dependency_kind = struct
  type t = Input | Missing | Output
end

module Diagnostic_kind = struct
  type t = Note | Warning | Error

  external name : t -> string = "llbuild_diagnostic_kind_name"
end

module Diagnostic = struct
  type t = {
    kind : Diagnostic_kind.t;
    filename : string option;
    line : int option;
    column : int option;
    message : string;
  }
end

module Cycle_action = struct
  type t = Force_build | Supply_prior_value
end

module Rule_run_reason = struct
  type t =
    | Never_built
    | Signature_changed
    | Invalid_value
    | Input_rebuilt of Build_key.t
    | Forced
end

module Scheduler_algorithm = struct
  type t = Command_name_priority | Fifo
end

module File_system_mode = struct
  type t = Full | Device_agnostic | Checksum_only
end

module Exit_status = struct
  type t = Unavailable | Exited of int | Signaled of int
end

module Process_result = struct
  type t = {
    result : Command_result.t;
    exit_status : Exit_status.t;
    user_time_microseconds : int;
    system_time_microseconds : int;
    max_rss_bytes : int;
    pid : int option;
  }
end

module Attribute = struct
  type t =
    | String of string
    | List of string list
    | Map of (string * string) list
end

module Command_interface = struct
  type t

  external request : t -> Build_key.t -> int -> bool -> unit
    = "llbuild_command_interface_request"

  external discovered_dependency : t -> Build_key.t -> unit
    = "llbuild_command_interface_discovered_dependency"

  external file_info : t -> string -> File_info.t
    = "llbuild_command_interface_file_info"

  type spawn_options = {
    environment : (string * string) list;
    working_directory : string;
    can_safely_interrupt : bool;
    on_started : (int -> unit) option;
    on_error : (string -> unit) option;
    on_output : (string -> unit) option;
  }

  external spawn : t -> string list -> spawn_options -> Process_result.t
    = "llbuild_command_interface_spawn"

  let request_single_use interface ~key ~input_id =
    request interface key input_id true

  let request interface ~key ~input_id = request interface key input_id false

  let spawn interface ?(environment = []) ?(working_directory = "")
      ?(can_safely_interrupt = true) ?on_started ?on_error ?on_output arguments
      =
    spawn interface arguments
      {
        environment;
        working_directory;
        can_safely_interrupt;
        on_started;
        on_error;
        on_output;
      }
end

module Execution_result = struct
  type t = { result : Command_result.t; value : Build_value.t option }

  let of_command_result result = { result; value = None }
  let succeeded = of_command_result Succeeded
  let failed = of_command_result Failed
  let cancelled = of_command_result Cancelled
  let skipped = of_command_result Skipped
  let succeeded_with_value value = { result = Succeeded; value = Some value }
end

module Completion = struct
  type t

  external complete : t -> Execution_result.t -> unit
    = "llbuild_completion_complete"
end

module Validity_check = struct
  type t

  external default : t -> bool = "llbuild_validity_fallback_check"
end

module External_command = struct
  type execution =
    | Blocking of (Command.t -> Command_interface.t -> Execution_result.t)
    | Detached of {
        start : Command.t -> Command_interface.t -> Completion.t -> unit;
        cancel : (Command.t -> unit) option;
      }

  type t = {
    attributes : (string * Attribute.t) list;
    signature : (Command.t -> string) option;
    start : Command.t -> Command_interface.t -> unit;
    provide_value :
      Command.t -> Command_interface.t -> input_id:int -> Build_value.t -> unit;
    execution : execution;
    is_result_valid :
      (Command.t -> Build_value.t -> default:(unit -> bool) -> bool) option;
  }

  let make ?(attributes = []) ?signature ?(start = fun _ _ -> ())
      ?(provide_value = fun _ _ ~input_id:_ _ -> ()) ?is_result_valid execution
      =
    { attributes; signature; start; provide_value; execution; is_result_valid }
end

let () =
  Callback.register "llbuild.check_result_validity"
    (fun is_result_valid command value check ->
      is_result_valid command value ~default:(fun () ->
          Validity_check.default check))

module Tool = struct
  type t = {
    create_command : string -> External_command.t option;
    create_custom_command : (Build_key.t -> External_command.t option) option;
  }

  let make ?create_custom_command create_command =
    { create_command; create_custom_command }
end

module File_system = struct
  type t = {
    create_directory : string -> bool;
    get_file_contents : string -> string option;
    remove : string -> bool;
    get_file_info : string -> File_info.t;
    get_link_info : string -> File_info.t;
    create_symlink : source:string -> target:string -> bool;
  }
end

type delegate = {
  file_system : File_system.t option;
  lookup_tool : string -> Tool.t option;
  handle_diagnostic : Diagnostic.t -> unit;
  had_command_failure : (unit -> unit) option;
  command_status_changed : Command.t -> Command_status.t -> unit;
  command_preparing : Command.t -> unit;
  should_command_start : (Command.t -> bool) option;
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
  cannot_build_node_due_to_multiple_producers :
    output:Build_key.t -> Command.t list -> unit;
  command_process_started : Command.t -> Process.t -> unit;
  command_process_had_error : Command.t -> Process.t -> string -> unit;
  command_process_had_output : Command.t -> Process.t -> string -> unit;
  command_process_finished : Command.t -> Process.t -> Process_result.t -> unit;
  determined_rule_needs_to_run : Build_key.t -> Rule_run_reason.t -> unit;
  cycle_detected : Build_key.t list -> unit;
  should_resolve_cycle :
    (Build_key.t list -> candidate:Build_key.t -> Cycle_action.t -> bool) option;
}

let default_delegate =
  {
    file_system = None;
    lookup_tool = (fun _ -> None);
    handle_diagnostic = ignore;
    had_command_failure = None;
    command_status_changed = (fun _ _ -> ());
    command_preparing = ignore;
    should_command_start = None;
    command_started = ignore;
    command_finished = (fun _ _ -> ());
    command_found_discovered_dependency = (fun _ ~path:_ _ -> ());
    command_had_error = (fun _ _ -> ());
    command_had_note = (fun _ _ -> ());
    command_had_warning = (fun _ _ -> ());
    command_cannot_build_output_due_to_missing_inputs =
      (fun _ ~output:_ ~inputs:_ -> ());
    choose_command_from_multiple_producers = None;
    cannot_build_node_due_to_multiple_producers = (fun ~output:_ _ -> ());
    command_process_started = (fun _ _ -> ());
    command_process_had_error = (fun _ _ _ -> ());
    command_process_had_output = (fun _ _ _ -> ());
    command_process_finished = (fun _ _ _ -> ());
    determined_rule_needs_to_run = (fun _ _ -> ());
    cycle_detected = ignore;
    should_resolve_cycle = None;
  }

module Description = struct
  type t

  external set_file_system_mode : t -> File_system_mode.t -> unit
    = "llbuild_description_set_file_system_mode"

  external add_target : t -> string -> string list -> unit
    = "llbuild_description_add_target"

  external set_default_target : t -> string -> bool
    = "llbuild_description_set_default_target"

  external set_node_attribute : t -> string -> string -> Attribute.t -> bool
    = "llbuild_description_set_node_attribute"

  external add_environment_base : t -> string -> (string * string) list -> bool
    = "llbuild_description_add_environment_base"

  external begin_command : t -> string -> string -> Command.t option
    = "llbuild_description_begin_command"

  external set_command_inputs : t -> Command.t -> string list -> unit
    = "llbuild_description_set_command_inputs"

  external set_command_outputs : t -> Command.t -> string list -> unit
    = "llbuild_description_set_command_outputs"

  external set_command_description : t -> Command.t -> string -> unit
    = "llbuild_description_set_command_description"

  external set_command_attribute :
    t -> Command.t -> string -> Attribute.t -> bool
    = "llbuild_description_set_command_attribute"

  external set_command_environment_base : t -> Command.t -> string -> bool
    = "llbuild_description_set_command_environment_base"

  external finish_command : t -> string -> Command.t -> unit
    = "llbuild_description_finish_command"

  external set_perform_ownership_analysis : t -> bool -> unit
    = "llbuild_description_set_perform_ownership_analysis"

  type error =
    | Unknown_target of string
    | Unknown_tool of string
    | Unknown_environment_base of string
    | Duplicate_environment_base of string
    | Invalid_attribute of string

  let add_target description ~name ~nodes = add_target description name nodes

  let set_default_target description name =
    if set_default_target description name then Ok ()
    else Error (Unknown_target name)

  let set_node_attribute description ~node ~name attribute =
    if set_node_attribute description node name attribute then Ok ()
    else Error (Invalid_attribute name)

  let add_environment_base description ~name bindings =
    if add_environment_base description name bindings then Ok ()
    else Error (Duplicate_environment_base name)

  let add_command description ~name ~tool ?(inputs = []) ?(outputs = [])
      ?description:text ?environment_base ?(attributes = []) () =
    match begin_command description name tool with
    | None -> Error (Unknown_tool tool)
    | Some command ->
        set_command_inputs description command inputs;
        set_command_outputs description command outputs;
        Option.iter (set_command_description description command) text;
        let base_result =
          match environment_base with
          | None -> Ok ()
          | Some base ->
              if set_command_environment_base description command base then
                Ok ()
              else Error (Unknown_environment_base base)
        in
        let configured =
          List.fold_left
            (fun configured (attribute_name, attribute) ->
              Result.bind configured (fun () ->
                  if
                    set_command_attribute description command attribute_name
                      attribute
                  then Ok ()
                  else Error (Invalid_attribute attribute_name)))
            base_result attributes
        in
        Result.map
          (fun () -> finish_command description name command)
          configured
end

type handle

type invocation = {
  build_file : string;
  database_path : string option;
  trace_file_path : string option;
  environment : (string * string) list option;
  show_verbose_status : bool;
  serial : bool;
  scheduler_algorithm : Scheduler_algorithm.t;
  scheduler_lanes : int;
  quality_of_service : int;
}

type t = handle

external create :
  invocation -> delegate -> (string * (Description.t -> unit)) option -> handle
  = "llbuild_build_system_create"

external destroy : t -> unit = "llbuild_build_system_destroy"
external initialize : t -> bool = "llbuild_build_system_initialize"
external build : t -> string -> bool = "llbuild_build_system_build"
external build_node : t -> string -> bool = "llbuild_build_system_build_node"
external cancel : t -> unit = "llbuild_build_system_cancel"

external take_failure : t -> (exn * Printexc.raw_backtrace) option
  = "llbuild_build_system_take_failure"

let quality_of_service_code = function
  | None -> 4
  | Some Quality_of_service.Default -> 0
  | Some User_initiated -> 1
  | Some Utility -> 2
  | Some Background -> 3

let absolute path =
  if Filename.is_relative path then Filename.concat (Sys.getcwd ()) path
  else path

let invocation ~build_file ?database_path ?trace_file_path ?environment
    ?(show_verbose_status = false) ?(serial = false)
    ?(scheduler_algorithm = Scheduler_algorithm.Command_name_priority)
    ?(scheduler_lanes = 0) ?quality_of_service () =
  {
    build_file;
    database_path = Option.map absolute database_path;
    trace_file_path;
    environment;
    show_verbose_status;
    serial;
    scheduler_algorithm;
    scheduler_lanes;
    quality_of_service = quality_of_service_code quality_of_service;
  }

let create_from_file ?database_path ?trace_file_path ?environment
    ?show_verbose_status ?serial ?scheduler_algorithm ?scheduler_lanes
    ?quality_of_service ~delegate build_file =
  create
    (invocation ~build_file ?database_path ?trace_file_path ?environment
       ?show_verbose_status ?serial ?scheduler_algorithm ?scheduler_lanes
       ?quality_of_service ())
    delegate None

let create ?database_path ?trace_file_path ?environment ?show_verbose_status
    ?serial ?scheduler_algorithm ?scheduler_lanes ?quality_of_service
    ?(origin = "<description>") ~delegate populate =
  create
    (invocation ~build_file:"" ?database_path ?trace_file_path ?environment
       ?show_verbose_status ?serial ?scheduler_algorithm ?scheduler_lanes
       ?quality_of_service ())
    delegate
    (Some (origin, populate))

let with_build_system build_system f =
  Fun.protect
    ~finally:(fun () -> destroy build_system)
    (fun () -> f build_system)

let reraise_failure build_system succeeded =
  Runtime.reraise (take_failure build_system);
  succeeded

let initialize build_system =
  reraise_failure build_system (initialize build_system)

let build ?(target = "") build_system =
  reraise_failure build_system (build build_system target)

let build_node build_system node =
  reraise_failure build_system (build_node build_system node)
