open Llbuild

exception Expected_failure of string

let check description condition = if not condition then failwith description

let check_equal description to_string expected actual =
  if expected <> actual then
    failwith
      (Printf.sprintf "%s: expected %s, got %s" description (to_string expected)
         (to_string actual))

let quote string = Printf.sprintf "%S" string

let rec remove_tree path =
  match Sys.is_directory path with
  | true ->
      Array.iter
        (fun entry -> remove_tree (Filename.concat path entry))
        (Sys.readdir path);
      Sys.rmdir path
  | false -> Sys.remove path
  | exception Sys_error _ -> ()

let with_temporary_directory f =
  let directory =
    Filename.concat
      (Filename.get_temp_dir_name ())
      (Printf.sprintf "llbuild-test-%d-%d" (Unix.getpid ())
         (Random.int 1_000_000_000))
  in
  Sys.mkdir directory 0o755;
  Fun.protect ~finally:(fun () -> remove_tree directory) (fun () -> f directory)

let read_file path = In_channel.with_open_bin path In_channel.input_all

let write_file path contents =
  Out_channel.with_open_bin path (fun channel ->
      Out_channel.output_string channel contents)

let counter () = Atomic.make 0
let bump counter = Atomic.incr counter

module Counts = struct
  type t = { mutex : Mutex.t; table : (string, int) Hashtbl.t }

  let create () = { mutex = Mutex.create (); table = Hashtbl.create 16 }

  let protect mutex f =
    Mutex.lock mutex;
    Fun.protect ~finally:(fun () -> Mutex.unlock mutex) f

  let bump counts key =
    protect counts.mutex (fun () ->
        Hashtbl.replace counts.table key
          (1 + Option.value ~default:0 (Hashtbl.find_opt counts.table key)))

  let get counts key =
    protect counts.mutex (fun () ->
        Option.value ~default:0 (Hashtbl.find_opt counts.table key))

  let total counts =
    protect counts.mutex (fun () ->
        Hashtbl.fold (fun _ count total -> count + total) counts.table 0)
end

(* Core engine *)

let constant value =
  Engine.Rule.make (fun () ->
      Engine.Task.make (fun task -> Engine.Task_interface.complete task value))

let sum_of ?on_run keys =
  Engine.Rule.make (fun () ->
      let values = Array.make (List.length keys) 0 in
      Engine.Task.make
        ~start:(fun task ->
          List.iteri
            (fun input_id key ->
              Engine.Task_interface.request task ~key ~input_id)
            keys)
        ~provide_value:(fun _ ~input_id value ->
          values.(input_id) <- int_of_string value)
        (fun task ->
          Option.iter (fun on_run -> on_run ()) on_run;
          Engine.Task_interface.complete task
            (string_of_int (Array.fold_left ( + ) 0 values))))

let test_engine_dependencies () =
  let lookup = function
    | "a" -> constant "1"
    | "b" -> constant "2"
    | "c" -> sum_of [ "a"; "b" ]
    | "total" -> sum_of [ "c"; "a"; "b"; "c" ]
    | key -> failwith ("unexpected key " ^ key)
  in
  Engine.with_engine lookup (fun engine ->
      match Engine.build engine "total" with
      | Ok value -> check_equal "total" quote "9" value
      | Error _ -> failwith "build failed")

let test_engine_incremental () =
  with_temporary_directory (fun directory ->
      let database = Filename.concat directory "engine.db" in
      let inputs = Hashtbl.create 4 in
      let runs = Counts.create () in
      let lookup key =
        match String.split_on_char ':' key with
        | [ "input"; name ] ->
            Engine.Rule.make
              ~is_result_valid:(fun value -> value = Hashtbl.find inputs name)
              (fun () ->
                Engine.Task.make (fun task ->
                    Counts.bump runs key;
                    Engine.Task_interface.complete task
                      (Hashtbl.find inputs name)))
        | [ "length"; name ] ->
            Engine.Rule.make (fun () ->
                let length = ref 0 in
                Engine.Task.make
                  ~start:(fun task ->
                    Engine.Task_interface.request task ~key:("input:" ^ name)
                      ~input_id:0)
                  ~provide_value:(fun _ ~input_id:_ value ->
                    length := String.length value)
                  (fun task ->
                    Counts.bump runs key;
                    Engine.Task_interface.complete task (string_of_int !length)))
        | [ "total" ] ->
            sum_of
              ~on_run:(fun () -> Counts.bump runs key)
              [ "length:a"; "length:b" ]
        | _ -> failwith ("unexpected key " ^ key)
      in
      let build_once () =
        Hashtbl.reset runs.table;
        Engine.with_engine lookup (fun engine ->
            (match
               Engine.attach_database engine ~path:database ~schema_version:1
             with
            | Ok () -> ()
            | Error message -> failwith message);
            match Engine.build engine "total" with
            | Ok value -> value
            | Error _ -> failwith "build failed")
      in
      Hashtbl.replace inputs "a" "xx";
      Hashtbl.replace inputs "b" "yyy";
      check_equal "first build" quote "5" (build_once ());
      check_equal "first build runs" string_of_int 5 (Counts.total runs);
      check_equal "unchanged build" quote "5" (build_once ());
      check_equal "unchanged build runs" string_of_int 0 (Counts.total runs);
      Hashtbl.replace inputs "a" "zz";
      check_equal "same length build" quote "5" (build_once ());
      check_equal "same length reran input" string_of_int 1
        (Counts.get runs "input:a");
      check_equal "same length reran length" string_of_int 1
        (Counts.get runs "length:a");
      check_equal "same length skipped total" string_of_int 0
        (Counts.get runs "total");
      check_equal "same length skipped b" string_of_int 0
        (Counts.get runs "length:b");
      Hashtbl.replace inputs "a" "zzzz";
      check_equal "longer build" quote "7" (build_once ());
      check_equal "longer reran total" string_of_int 1 (Counts.get runs "total"))

let test_engine_cycle () =
  let requesting other =
    Engine.Rule.make (fun () ->
        Engine.Task.make
          ~start:(fun task ->
            Engine.Task_interface.request task ~key:other ~input_id:0)
          (fun task -> Engine.Task_interface.complete task "done"))
  in
  let lookup = function
    | "x" -> requesting "y"
    | "y" -> requesting "z"
    | "z" -> requesting "x"
    | key -> failwith ("unexpected key " ^ key)
  in
  Engine.with_engine lookup (fun engine ->
      match Engine.build engine "x" with
      | Ok _ -> failwith "a cycle built"
      | Error { cycle = Some cycle; _ } ->
          check "cycle names every key"
            (List.for_all (fun key -> List.mem key cycle) [ "x"; "y"; "z" ])
      | Error { cycle = None; _ } -> failwith "no cycle reported")

let test_engine_exception () =
  with_temporary_directory (fun directory ->
      let database = Filename.concat directory "engine.db" in
      let explode = Atomic.make true in
      let runs = Counts.create () in
      let lookup = function
        | "boom" ->
            Engine.Rule.make (fun () ->
                Engine.Task.make (fun task ->
                    Counts.bump runs "boom";
                    if Atomic.get explode then raise (Expected_failure "boom");
                    Engine.Task_interface.complete task "40"))
        | "other" -> constant "2"
        | "total" -> sum_of [ "other"; "boom" ]
        | key -> failwith ("unexpected key " ^ key)
      in
      let attach engine =
        match
          Engine.attach_database engine ~path:database ~schema_version:1
        with
        | Ok () -> ()
        | Error message -> failwith message
      in
      Engine.with_engine lookup (fun engine ->
          attach engine;
          (match Engine.build engine "total" with
          | _ -> failwith "the exception was swallowed"
          | exception Expected_failure "boom" -> ());
          Atomic.set explode false;
          match Engine.build engine "total" with
          | Ok value ->
              check_equal "same engine after exception" quote "42" value
          | Error _ -> failwith "build after exception failed");
      Hashtbl.reset runs.table;
      Atomic.set explode true;
      Engine.with_engine lookup (fun engine ->
          attach engine;
          match Engine.build engine "total" with
          | Ok _ -> ()
          | Error _ -> failwith "build failed");
      check_equal "a completed rule stays up to date" string_of_int 0
        (Counts.get runs "boom"));
  with_temporary_directory (fun directory ->
      let database = Filename.concat directory "engine.db" in
      let explode = Atomic.make true in
      let runs = Counts.create () in
      let lookup = function
        | "boom" ->
            Engine.Rule.make (fun () ->
                Engine.Task.make (fun task ->
                    Counts.bump runs "boom";
                    if Atomic.get explode then raise (Expected_failure "boom");
                    Engine.Task_interface.complete task "1"))
        | "total" -> sum_of [ "boom" ]
        | key -> failwith ("unexpected key " ^ key)
      in
      let build () =
        Engine.with_engine lookup (fun engine ->
            ignore
              (Engine.attach_database engine ~path:database ~schema_version:1);
            Engine.build engine "total")
      in
      (match build () with
      | _ -> failwith "the exception was swallowed"
      | exception Expected_failure "boom" -> ());
      Atomic.set explode false;
      (match build () with
      | Ok value -> check_equal "rebuilt after exception" quote "1" value
      | Error _ -> failwith "build failed");
      check_equal "the failed rule reran" string_of_int 2
        (Counts.get runs "boom"));
  let lookup = function
    | "bad" -> raise (Expected_failure "lookup")
    | key -> constant key
  in
  Engine.with_engine lookup (fun engine ->
      match Engine.build engine "bad" with
      | _ -> failwith "the lookup exception was swallowed"
      | exception Expected_failure "lookup" -> ())

let test_engine_asynchronous_completion () =
  let keys = List.init 50 (fun index -> Printf.sprintf "leaf-%d" index) in
  let lookup = function
    | "root" -> sum_of keys
    | _ ->
        Engine.Rule.make (fun () ->
            Engine.Task.make (fun task ->
                ignore
                  (Thread.create
                     (fun () ->
                       Thread.delay 0.001;
                       Engine.Task_interface.complete task "1")
                     ())))
  in
  Engine.with_engine lookup (fun engine ->
      match Engine.build engine "root" with
      | Ok value -> check_equal "asynchronous sum" quote "50" value
      | Error _ -> failwith "build failed")

let test_engine_garbage_collection () =
  let depth = 300 in
  let collections = counter () in
  let collect () =
    bump collections;
    if Atomic.get collections mod 7 = 0 then Gc.compact () else Gc.full_major ()
  in
  let lookup key =
    let index = int_of_string key in
    collect ();
    Engine.Rule.make
      ~is_result_valid:(fun _ ->
        collect ();
        true)
      (fun () ->
        collect ();
        let payload = ref "" in
        Engine.Task.make
          ~start:(fun task ->
            collect ();
            if index > 0 then
              Engine.Task_interface.request task
                ~key:(string_of_int (index - 1))
                ~input_id:index)
          ~provide_value:(fun _ ~input_id value ->
            collect ();
            check "input identifier survives" (input_id = index);
            payload := value)
          (fun task ->
            collect ();
            let garbage =
              List.init 1000 (fun item ->
                  String.make 8 'x' ^ string_of_int item)
            in
            ignore (Sys.opaque_identity garbage);
            Engine.Task_interface.complete task (!payload ^ "+")))
  in
  Engine.with_engine lookup (fun engine ->
      match Engine.build engine (string_of_int (depth - 1)) with
      | Ok value ->
          check_equal "chained value" string_of_int depth (String.length value)
      | Error _ -> failwith "build failed")

let test_engine_misuse () =
  let saved = ref None in
  let lookup _ =
    Engine.Rule.make (fun () ->
        Engine.Task.make (fun task ->
            saved := Some task;
            Engine.Task_interface.complete task "value"))
  in
  Engine.with_engine lookup (fun engine ->
      ignore (Engine.build engine "key");
      match !saved with
      | None -> failwith "the task never ran"
      | Some task -> (
          match Engine.Task_interface.complete task "again" with
          | () -> failwith "completed twice"
          | exception Invalid_argument _ -> ()));
  let engine = Engine.create (fun _ -> constant "") in
  Engine.destroy engine;
  Engine.destroy engine;
  match Engine.build engine "key" with
  | _ -> failwith "built with a destroyed engine"
  | exception Invalid_argument _ -> ()

(* Keys, values and databases *)

let test_build_key_round_trip () =
  let keys =
    Build_key.
      [
        Command "compile";
        Custom_task { name = "task"; data = "binary\000data\255" };
        Directory_contents "/tmp";
        Filtered_directory_contents
          { path = "/src"; filters = [ "*.o"; "*.a" ] };
        Directory_tree_signature { path = "/tree"; filters = [ ".git" ] };
        Directory_tree_structure_signature { path = "/tree"; filters = [] };
        Node "/out/file";
        Stat "/stat";
        Target "all";
      ]
  in
  List.iter
    (fun key ->
      check_equal "key round trip" Build_key.to_string key
        (Build_key.of_data (Build_key.to_data key)))
    keys

let test_build_value_round_trip () =
  let info =
    File_info.
      {
        device = 1L;
        inode = Int64.max_int;
        mode = 0o100644;
        size = 4096L;
        modification_time = { seconds = 1_700_000_000L; nanoseconds = 5 };
      }
  in
  let values =
    Build_value.
      [
        Invalid;
        Virtual_input;
        Existing_input info;
        Missing_input;
        Directory_contents { info; contents = [ "a"; "b" ] };
        Directory_tree_signature 42L;
        Directory_tree_structure_signature (-1L);
        Stale_file_removal [ "x"; "y" ];
        Missing_output;
        Failed_input;
        Successful_command [ info; File_info.missing ];
        Failed_command;
        Propagated_failure_command;
        Cancelled_command;
        Skipped_command;
        Target;
        Filtered_directory_contents [ "c" ];
        Successful_command_with_output_signature
          { outputs = [ info ]; signature = 7L };
      ]
  in
  List.iteri
    (fun index value ->
      check
        (Printf.sprintf "value %d round trip" index)
        (Build_value.equal value
           (Build_value.of_data (Build_value.to_data value))))
    values

let test_database_errors () =
  with_temporary_directory (fun directory ->
      match
        Database.open_
          ~path:(Filename.concat directory "missing/nested.db")
          ~schema_version:1
      with
      | Ok _ -> failwith "opened a database in a missing directory"
      | Error message -> check "error message" (String.length message > 0))

(* Build system *)

let unix_only f () = if Sys.unix then f ()

module Events = struct
  type t = {
    started : Counts.t;
    finished : Counts.t;
    diagnostics : string list Atomic.t;
    cycles : Build_key.t list list Atomic.t;
  }

  let create () =
    {
      started = Counts.create ();
      finished = Counts.create ();
      diagnostics = Atomic.make [];
      cycles = Atomic.make [];
    }

  let rec push atomic item =
    let items = Atomic.get atomic in
    if not (Atomic.compare_and_set atomic items (item :: items)) then
      push atomic item

  let delegate ?(lookup_tool = fun _ -> None) events =
    {
      Build_system.default_delegate with
      lookup_tool;
      handle_diagnostic =
        (fun diagnostic -> push events.diagnostics diagnostic.message);
      command_started =
        (fun command ->
          Counts.bump events.started (Build_system.Command.name command));
      command_finished =
        (fun command _ ->
          Counts.bump events.finished (Build_system.Command.name command));
      command_had_error = (fun _ message -> push events.diagnostics message);
      cycle_detected = (fun keys -> push events.cycles keys);
    }
end

let ok_or_fail = function
  | Ok () -> ()
  | Error (Build_system.Description.Unknown_tool tool) ->
      failwith ("unknown tool " ^ tool)
  | Error _ -> failwith "description error"

let shell_command description ~directory ~name ?(inputs = []) ~outputs script =
  let path file = Filename.concat directory file in
  ok_or_fail
    (Build_system.Description.add_command description ~name ~tool:"shell"
       ~inputs:(List.map path inputs) ~outputs:(List.map path outputs)
       ~description:name
       ~attributes:[ ("args", Build_system.Attribute.String script) ]
       ())

let test_shell_commands =
  unix_only (fun () ->
      with_temporary_directory (fun directory ->
          let database = Filename.concat directory "build.db" in
          let path file = Filename.concat directory file in
          let populate description =
            shell_command description ~directory ~name:"write-a"
              ~outputs:[ "a.txt" ]
              (Printf.sprintf "printf hello > %s"
                 (Filename.quote (path "a.txt")));
            shell_command description ~directory ~name:"copy-b"
              ~inputs:[ "a.txt" ] ~outputs:[ "b.txt" ]
              (Printf.sprintf "cp %s %s"
                 (Filename.quote (path "a.txt"))
                 (Filename.quote (path "b.txt")));
            Build_system.Description.add_target description ~name:"all"
              ~nodes:[ path "b.txt" ];
            ok_or_fail
              (Build_system.Description.set_default_target description "all")
          in
          let build_once () =
            let events = Events.create () in
            let system =
              Build_system.create ~database_path:database
                ~delegate:(Events.delegate events) populate
            in
            Build_system.with_build_system system (fun system ->
                check "initialize" (Build_system.initialize system);
                let succeeded = Build_system.build system in
                (succeeded, events))
          in
          let succeeded, events = build_once () in
          check "first build" succeeded;
          check_equal "output" quote "hello" (read_file (path "b.txt"));
          check_equal "first build ran both" string_of_int 2
            (Counts.total events.started);
          let succeeded, events = build_once () in
          check "second build" succeeded;
          check_equal "second build ran nothing" string_of_int 0
            (Counts.total events.started);
          Sys.remove (path "b.txt");
          let succeeded, events = build_once () in
          check "third build" succeeded;
          check_equal "third build reran the copy" string_of_int 1
            (Counts.get events.started "copy-b");
          check_equal "third build kept the write" string_of_int 0
            (Counts.get events.started "write-a");
          match
            Database.with_database ~path:database
              ~schema_version:Database.build_system_schema_version
              (fun database -> Database.keys database)
          with
          | Ok (Ok keys) ->
              check "database lists commands"
                (List.mem (Build_key.Command "copy-b") keys)
          | Ok (Error message) | Error message -> failwith message))

let ocaml_tool ~executions ?(fail_on = "") ?(signature = "v1") directory =
  let execute name _command _interface =
    bump executions;
    if name = fail_on then raise (Expected_failure name);
    write_file (Filename.concat directory name) name;
    Build_system.Execution_result.succeeded
  in
  Build_system.Tool.make (fun name ->
      Some
        (Build_system.External_command.make
           ~signature:(fun _ -> signature)
           (Blocking (execute name))))

let ocaml_command description ~directory name =
  ok_or_fail
    (Build_system.Description.add_command description ~name ~tool:"ocaml"
       ~outputs:[ Filename.concat directory name ]
       ())

let test_external_commands () =
  with_temporary_directory (fun directory ->
      let database = Filename.concat directory "build.db" in
      let names = [ "one"; "two"; "three" ] in
      let build_once ?signature () =
        let executions = counter () in
        let tool = ocaml_tool ~executions ?signature directory in
        let events = Events.create () in
        let populate description =
          List.iter (ocaml_command description ~directory) names;
          Build_system.Description.add_target description ~name:"all"
            ~nodes:(List.map (Filename.concat directory) names)
        in
        let system =
          Build_system.create ~database_path:database
            ~delegate:
              (Events.delegate
                 ~lookup_tool:(function "ocaml" -> Some tool | _ -> None)
                 events)
            populate
        in
        Build_system.with_build_system system (fun system ->
            check "build" (Build_system.build ~target:"all" system));
        Atomic.get executions
      in
      check_equal "first build" string_of_int 3 (build_once ());
      check_equal "output written" quote "two"
        (read_file (Filename.concat directory "two"));
      check_equal "unchanged build" string_of_int 0 (build_once ());
      check_equal "changed signature" string_of_int 3
        (build_once ~signature:"v2" ()))

let test_custom_values () =
  let validity_checks = counter () in
  let command =
    Build_system.External_command.make
      ~is_result_valid:(fun _ value ~default ->
        bump validity_checks;
        ignore (default ());
        value = Build_value.Directory_tree_signature 99L)
      (Blocking
         (fun _ _ ->
           Build_system.Execution_result.succeeded_with_value
             (Build_value.Directory_tree_signature 99L)))
  in
  let seen = Atomic.make None in
  let consumer =
    Build_system.External_command.make
      ~start:(fun _ interface ->
        Build_system.Command_interface.request interface
          ~key:(Build_key.Command "producer") ~input_id:3)
      ~provide_value:(fun _ _ ~input_id value ->
        check "input identifier" (input_id = 3);
        Atomic.set seen (Some value))
      (Blocking (fun _ _ -> Build_system.Execution_result.succeeded))
  in
  let tool =
    Build_system.Tool.make (function
      | "producer" -> Some command
      | "consumer" -> Some consumer
      | _ -> None)
  in
  let populate description =
    ok_or_fail
      (Build_system.Description.add_command description ~name:"producer"
         ~tool:"custom" ~outputs:[ "<produced>" ] ());
    ok_or_fail
      (Build_system.Description.add_command description ~name:"consumer"
         ~tool:"custom" ~outputs:[ "<consumed>" ] ());
    Build_system.Description.add_target description ~name:"all"
      ~nodes:[ "<consumed>"; "<produced>" ]
  in
  let system =
    Build_system.create
      ~delegate:
        (Events.delegate
           ~lookup_tool:(function "custom" -> Some tool | _ -> None)
           (Events.create ()))
      populate
  in
  Build_system.with_build_system system (fun system ->
      check "build" (Build_system.build ~target:"all" system));
  match Atomic.get seen with
  | Some (Build_value.Directory_tree_signature 99L) -> ()
  | Some _ -> failwith "the consumer saw the wrong value"
  | None -> failwith "the consumer never saw the value"

let test_detached_commands () =
  let cancelled = counter () in
  let command =
    Build_system.External_command.make
      (Detached
         {
           start =
             (fun _ _ completion ->
               ignore
                 (Thread.create
                    (fun () ->
                      Thread.delay 0.01;
                      Build_system.Completion.complete completion
                        Build_system.Execution_result.succeeded)
                    ()));
           cancel = Some (fun _ -> bump cancelled);
         })
  in
  let tool = Build_system.Tool.make (fun _ -> Some command) in
  let events = Events.create () in
  let names =
    List.init 20 (fun index -> Printf.sprintf "<detached-%d>" index)
  in
  let populate description =
    List.iter
      (fun name ->
        ok_or_fail
          (Build_system.Description.add_command description ~name
             ~tool:"detached" ~outputs:[ name ] ()))
      names;
    Build_system.Description.add_target description ~name:"all" ~nodes:names
  in
  let system =
    Build_system.create ~scheduler_lanes:2
      ~delegate:
        (Events.delegate
           ~lookup_tool:(function "detached" -> Some tool | _ -> None)
           events)
      populate
  in
  Build_system.with_build_system system (fun system ->
      check "build" (Build_system.build ~target:"all" system));
  check_equal "every detached command finished" string_of_int 20
    (Counts.total events.finished);
  check_equal "nothing cancelled" string_of_int 0 (Atomic.get cancelled)

let test_spawn =
  unix_only (fun () ->
      let output = Buffer.create 16 in
      let started = Atomic.make None in
      let result = Atomic.make None in
      let command =
        Build_system.External_command.make
          (Blocking
             (fun _ interface ->
               let process_result =
                 Build_system.Command_interface.spawn interface
                   ~environment:[ ("GREETING", "spawned") ]
                   ~on_started:(fun pid -> Atomic.set started (Some pid))
                   ~on_output:(Buffer.add_string output)
                   [ "/bin/sh"; "-c"; "printf \"$GREETING\"; exit 3" ]
               in
               Atomic.set result (Some process_result);
               Build_system.Execution_result.succeeded))
      in
      let tool = Build_system.Tool.make (fun _ -> Some command) in
      let populate description =
        ok_or_fail
          (Build_system.Description.add_command description ~name:"spawner"
             ~tool:"spawning" ~outputs:[ "<spawned>" ] ());
        Build_system.Description.add_target description ~name:"all"
          ~nodes:[ "<spawned>" ]
      in
      let system =
        Build_system.create
          ~delegate:
            (Events.delegate
               ~lookup_tool:(function "spawning" -> Some tool | _ -> None)
               (Events.create ()))
          populate
      in
      Build_system.with_build_system system (fun system ->
          check "build" (Build_system.build ~target:"all" system));
      check_equal "spawned output" quote "spawned" (Buffer.contents output);
      check "process started" (Option.is_some (Atomic.get started));
      match Atomic.get result with
      | Some { exit_status; result; _ } ->
          check "exit status" (exit_status = Build_system.Exit_status.Exited 3);
          check "failed result" (result = Build_system.Command_result.Failed)
      | None -> failwith "no process result")

let test_cancellation =
  unix_only (fun () ->
      with_temporary_directory (fun directory ->
          let events = Events.create () in
          let populate description =
            shell_command description ~directory ~name:"sleep"
              ~outputs:[ "never" ] "sleep 30";
            Build_system.Description.add_target description ~name:"all"
              ~nodes:[ Filename.concat directory "never" ]
          in
          let system =
            Build_system.create ~delegate:(Events.delegate events) populate
          in
          Build_system.with_build_system system (fun system ->
              let canceller =
                Thread.create
                  (fun () ->
                    while Counts.total events.started = 0 do
                      Thread.delay 0.01
                    done;
                    Thread.delay 0.1;
                    Build_system.cancel system)
                  ()
              in
              let started = Unix.gettimeofday () in
              let succeeded = Build_system.build ~target:"all" system in
              Thread.join canceller;
              check "cancelled build fails" (not succeeded);
              check "cancelled promptly" (Unix.gettimeofday () -. started < 10.))))

let test_parallel_lanes () =
  let count = 400 in
  let executions = counter () in
  let collections = counter () in
  let command name =
    Build_system.External_command.make
      ~signature:(fun _ -> name)
      (Blocking
         (fun command _ ->
           bump executions;
           check "command name" (Build_system.Command.name command = name);
           let garbage = List.init 200 (fun index -> string_of_int index) in
           ignore (Sys.opaque_identity garbage);
           if Atomic.fetch_and_add collections 1 mod 25 = 0 then
             Gc.full_major ();
           if Atomic.get collections mod 97 = 0 then Gc.compact ();
           Build_system.Execution_result.succeeded))
  in
  let tool = Build_system.Tool.make (fun name -> Some (command name)) in
  let names = List.init count (fun index -> Printf.sprintf "<lane-%d>" index) in
  let populate description =
    List.iter
      (fun name ->
        ok_or_fail
          (Build_system.Description.add_command description ~name ~tool:"lanes"
             ~outputs:[ name ] ()))
      names;
    Build_system.Description.add_target description ~name:"all" ~nodes:names
  in
  let events = Events.create () in
  let system =
    Build_system.create ~scheduler_lanes:16
      ~delegate:
        (Events.delegate
           ~lookup_tool:(function "lanes" -> Some tool | _ -> None)
           events)
      populate
  in
  Build_system.with_build_system system (fun system ->
      check "build" (Build_system.build ~target:"all" system));
  check_equal "every command executed" string_of_int count
    (Atomic.get executions);
  check_equal "every command started" string_of_int count
    (Counts.total events.started)

let test_build_system_exceptions () =
  with_temporary_directory (fun directory ->
      let executions = counter () in
      let tool = ocaml_tool ~executions ~fail_on:"bad-17" directory in
      let names = List.init 60 (fun index -> Printf.sprintf "bad-%d" index) in
      let populate description =
        List.iter (ocaml_command description ~directory) names;
        Build_system.Description.add_target description ~name:"all"
          ~nodes:(List.map (Filename.concat directory) names)
      in
      let system =
        Build_system.create ~scheduler_lanes:4
          ~delegate:
            (Events.delegate
               ~lookup_tool:(function "ocaml" -> Some tool | _ -> None)
               (Events.create ()))
          populate
      in
      Build_system.with_build_system system (fun system ->
          match Build_system.build ~target:"all" system with
          | _ -> failwith "the command exception was swallowed"
          | exception Expected_failure "bad-17" -> ()));
  let system =
    Build_system.create ~delegate:Build_system.default_delegate (fun _ ->
        raise (Expected_failure "populate"))
  in
  Build_system.with_build_system system (fun system ->
      match Build_system.initialize system with
      | _ -> failwith "the populate exception was swallowed"
      | exception Expected_failure "populate" -> ());
  let tool =
    Build_system.Tool.make (fun _ -> raise (Expected_failure "tool"))
  in
  let system =
    Build_system.create
      ~delegate:
        {
          Build_system.default_delegate with
          lookup_tool = (fun _ -> Some tool);
        }
      (fun description ->
        ignore
          (Build_system.Description.add_command description ~name:"x"
             ~tool:"anything" ()))
  in
  Build_system.with_build_system system (fun system ->
      match Build_system.build system with
      | _ -> failwith "the tool exception was swallowed"
      | exception Expected_failure "tool" -> ());
  let executions = counter () in
  let tool = ocaml_tool ~executions (Filename.get_temp_dir_name ()) in
  let system =
    Build_system.create
      ~delegate:
        {
          Build_system.default_delegate with
          lookup_tool = (fun _ -> Some tool);
          command_started = (fun _ -> raise (Expected_failure "delegate"));
        }
      (fun description ->
        ok_or_fail
          (Build_system.Description.add_command description ~name:"<started>"
             ~tool:"ocaml" ~outputs:[ "<started-output>" ] ());
        Build_system.Description.add_target description ~name:"all"
          ~nodes:[ "<started-output>" ])
  in
  Build_system.with_build_system system (fun system ->
      match Build_system.build ~target:"all" system with
      | _ -> failwith "the delegate exception was swallowed"
      | exception Expected_failure "delegate" -> ())

let test_description_errors () =
  let events = Events.create () in
  let errors = Atomic.make [] in
  let populate description =
    let record result =
      match result with Ok () -> () | Error error -> Events.push errors error
    in
    record
      (Build_system.Description.add_command description ~name:"x"
         ~tool:"no-such-tool" ());
    record (Build_system.Description.set_default_target description "missing");
    record
      (Build_system.Description.add_command description ~name:"y" ~tool:"phony"
         ~environment_base:"nowhere" ());
    record
      (Build_system.Description.add_environment_base description ~name:"base"
         [ ("A", "1") ]);
    record
      (Build_system.Description.add_environment_base description ~name:"base"
         [ ("A", "2") ])
  in
  let system =
    Build_system.create ~delegate:(Events.delegate events) populate
  in
  Build_system.with_build_system system (fun system ->
      ignore (Build_system.initialize system));
  let errors = Atomic.get errors in
  check "unknown tool"
    (List.mem (Build_system.Description.Unknown_tool "no-such-tool") errors);
  check "unknown target"
    (List.mem (Build_system.Description.Unknown_target "missing") errors);
  check "unknown environment base"
    (List.mem (Build_system.Description.Unknown_environment_base "nowhere")
       errors);
  check "duplicate environment base"
    (List.mem (Build_system.Description.Duplicate_environment_base "base")
       errors)

let test_build_system_cycle =
  unix_only (fun () ->
      with_temporary_directory (fun directory ->
          let events = Events.create () in
          let populate description =
            shell_command description ~directory ~name:"left"
              ~inputs:[ "right" ] ~outputs:[ "left" ] "true";
            shell_command description ~directory ~name:"right"
              ~inputs:[ "left" ] ~outputs:[ "right" ] "true";
            Build_system.Description.add_target description ~name:"all"
              ~nodes:[ Filename.concat directory "left" ]
          in
          let system =
            Build_system.create ~delegate:(Events.delegate events) populate
          in
          Build_system.with_build_system system (fun system ->
              check "cycle fails"
                (not (Build_system.build ~target:"all" system)));
          check "cycle reported" (Atomic.get events.cycles <> [])))

let test_file_system_delegate =
  unix_only (fun () ->
      with_temporary_directory (fun directory ->
          let lookups = counter () in
          let file_info path =
            bump lookups;
            match Unix.LargeFile.stat path with
            | stat ->
                File_info.
                  {
                    device = Int64.of_int stat.st_dev;
                    inode = Int64.of_int stat.st_ino;
                    mode = stat.st_perm;
                    size = stat.st_size;
                    modification_time =
                      {
                        seconds = Int64.of_float stat.st_mtime;
                        nanoseconds =
                          int_of_float (Float.rem stat.st_mtime 1. *. 1e9);
                      };
                  }
            | exception Unix.Unix_error _ -> File_info.missing
          in
          let file_system =
            Build_system.File_system.
              {
                create_directory =
                  (fun path ->
                    (try Sys.mkdir path 0o755 with Sys_error _ -> ());
                    Sys.file_exists path);
                get_file_contents =
                  (fun path ->
                    if Sys.file_exists path then Some (read_file path) else None);
                remove =
                  (fun path ->
                    match Sys.remove path with
                    | () -> true
                    | exception Sys_error _ -> false);
                get_file_info = file_info;
                get_link_info = file_info;
                create_symlink =
                  (fun ~source ~target ->
                    match Unix.symlink target source with
                    | () -> true
                    | exception Unix.Unix_error _ -> false);
              }
          in
          let populate description =
            shell_command description ~directory ~name:"touch"
              ~outputs:[ "touched" ]
              (Printf.sprintf "touch %s"
                 (Filename.quote (Filename.concat directory "touched")));
            Build_system.Description.add_target description ~name:"all"
              ~nodes:[ Filename.concat directory "touched" ]
          in
          let system =
            Build_system.create
              ~delegate:
                {
                  (Events.delegate (Events.create ())) with
                  file_system = Some file_system;
                }
              populate
          in
          Build_system.with_build_system system (fun system ->
              check "build" (Build_system.build ~target:"all" system));
          check "file system consulted" (Atomic.get lookups > 0)))

let test_manifest_file =
  unix_only (fun () ->
      with_temporary_directory (fun directory ->
          let manifest = Filename.concat directory "build.llbuild" in
          let output = Filename.concat directory "manifest-output" in
          write_file manifest
            (Printf.sprintf
               "client:\n\
               \  name: basic\n\
                targets:\n\
               \  \"\": [\"%s\"]\n\
                commands:\n\
               \  write:\n\
               \    tool: shell\n\
               \    outputs: [\"%s\"]\n\
               \    args: printf manifest > %s\n"
               output output (Filename.quote output));
          let system =
            Build_system.create_from_file
              ~delegate:(Events.delegate (Events.create ()))
              manifest
          in
          Build_system.with_build_system system (fun system ->
              check "build" (Build_system.build system));
          check_equal "manifest output" quote "manifest" (read_file output)))

let test_ninja () =
  with_temporary_directory (fun directory ->
      let manifest = Filename.concat directory "build.ninja" in
      write_file manifest
        "cflags = -O2\n\
         rule cc\n\
        \  command = cc $cflags -c $in -o $out\n\
        \  description = CC $out\n\
         build main.o: cc main.c | header.h || generated\n\
         default main.o\n";
      match Ninja.load ~working_directory:directory manifest with
      | Error message -> failwith message
      | Ok { statements = [ statement ]; default_targets } ->
          check_equal "command" quote "cc -O2 -c main.c -o main.o"
            statement.command;
          check_equal "description" quote "CC main.o" statement.description;
          check_equal "rule" quote "cc" statement.rule.name;
          check "inputs" (statement.explicit_inputs = [ "main.c" ]);
          check "implicit inputs" (statement.implicit_inputs = [ "header.h" ]);
          check "order-only inputs"
            (statement.order_only_inputs = [ "generated" ]);
          check "outputs" (statement.outputs = [ "main.o" ]);
          check "default targets" (default_targets = [ "main.o" ])
      | Ok _ -> failwith "unexpected statements");
  match Ninja.load "/nonexistent/build.ninja" with
  | Ok _ -> failwith "loaded a missing manifest"
  | Error _ -> ()

let test_general () =
  check "version" (String.length (version ()) > 0);
  check_equal "api version" string_of_int 22 (api_version ());
  Tracing.enable ();
  Tracing.disable ();
  let original = Quality_of_service.get () in
  Quality_of_service.set Utility;
  check "quality of service" (Quality_of_service.get () = Utility);
  Quality_of_service.set original;
  check_equal "diagnostic name" quote "warning"
    (Build_system.Diagnostic_kind.name Warning)

let tests =
  [
    ("general", test_general);
    ("engine dependencies", test_engine_dependencies);
    ("engine incremental", test_engine_incremental);
    ("engine cycle", test_engine_cycle);
    ("engine exception", test_engine_exception);
    ("engine asynchronous completion", test_engine_asynchronous_completion);
    ("engine garbage collection", test_engine_garbage_collection);
    ("engine misuse", test_engine_misuse);
    ("build key round trip", test_build_key_round_trip);
    ("build value round trip", test_build_value_round_trip);
    ("database errors", test_database_errors);
    ("shell commands", test_shell_commands);
    ("external commands", test_external_commands);
    ("custom values", test_custom_values);
    ("detached commands", test_detached_commands);
    ("spawn", test_spawn);
    ("cancellation", test_cancellation);
    ("parallel lanes", test_parallel_lanes);
    ("build system exceptions", test_build_system_exceptions);
    ("description errors", test_description_errors);
    ("build system cycle", test_build_system_cycle);
    ("file system delegate", test_file_system_delegate);
    ("manifest file", test_manifest_file);
    ("ninja", test_ninja);
  ]

let () =
  Random.self_init ();
  Printexc.record_backtrace true;
  let failures =
    List.fold_left
      (fun failures (name, test) ->
        match test () with
        | () ->
            Printf.printf "ok %s\n%!" name;
            failures
        | exception exn ->
            Printf.printf "FAIL %s: %s\n%s%!" name (Printexc.to_string exn)
              (Printexc.get_backtrace ());
            failures + 1)
      0 tests
  in
  Printf.printf "%d of %d tests failed\n" failures (List.length tests);
  if failures > 0 then exit 1
