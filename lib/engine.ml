module Rule_status = struct
  type t = Scanning | Up_to_date | Complete
end

module Task_interface = struct
  type t

  external request : t -> string -> int -> unit = "llbuild_task_request"
  external must_follow : t -> string -> unit = "llbuild_task_must_follow"

  external discovered_dependency : t -> string -> unit
    = "llbuild_task_discovered_dependency"

  external complete : t -> string -> bool -> unit = "llbuild_task_complete"

  let request task_interface ~key ~input_id =
    request task_interface key input_id

  let complete ?(force_change = false) task_interface value =
    complete task_interface value force_change
end

module Task = struct
  type t = {
    start : Task_interface.t -> unit;
    provide_value : Task_interface.t -> input_id:int -> string -> unit;
    inputs_available : Task_interface.t -> unit;
  }

  let make ?(start = ignore) ?(provide_value = fun _ ~input_id:_ _ -> ())
      inputs_available =
    { start; provide_value; inputs_available }
end

module Rule = struct
  type t = {
    create_task : unit -> Task.t;
    is_result_valid : (string -> bool) option;
    update_status : (Rule_status.t -> unit) option;
  }

  let make ?is_result_valid ?update_status create_task =
    { create_task; is_result_valid; update_status }
end

module Build_failure = struct
  type t = { errors : string list; cycle : string list option }
end

type handle

type delegate = {
  lookup_rule : string -> Rule.t;
  error : string -> unit;
  cycle_detected : string list -> unit;
}

type report = {
  mutable errors : string list;
  mutable cycle : string list option;
}

type t = { handle : handle; report : report }

external create_handle : delegate -> handle = "llbuild_engine_create"
external destroy : handle -> unit = "llbuild_engine_destroy"

external attach_database : handle -> string -> int -> (unit, string) result
  = "llbuild_engine_attach_database"

external build : handle -> string -> string option = "llbuild_engine_build"

external take_failure : handle -> (exn * Printexc.raw_backtrace) option
  = "llbuild_engine_take_failure"

let create lookup_rule =
  let report = { errors = []; cycle = None } in
  let delegate =
    {
      lookup_rule;
      error = (fun message -> report.errors <- message :: report.errors);
      cycle_detected = (fun keys -> report.cycle <- Some keys);
    }
  in
  { handle = create_handle delegate; report }

let destroy engine = destroy engine.handle

let with_engine lookup_rule f =
  let engine = create lookup_rule in
  Fun.protect ~finally:(fun () -> destroy engine) (fun () -> f engine)

let attach_database engine ~path ~schema_version =
  attach_database engine.handle path schema_version

let build engine key =
  engine.report.errors <- [];
  engine.report.cycle <- None;
  let value = build engine.handle key in
  Runtime.reraise (take_failure engine.handle);
  match value with
  | Some value -> Ok value
  | None ->
      Error
        {
          Build_failure.errors = List.rev engine.report.errors;
          cycle = engine.report.cycle;
        }
