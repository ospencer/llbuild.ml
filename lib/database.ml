type t

module Rule_result = struct
  type t = {
    value : string;
    signature : int64;
    computed_at : int;
    built_at : int;
    started_at : float;
    finished_at : float;
    dependencies : Build_key.t list;
  }
end

type entry = { key : Build_key.t; result : Rule_result.t }

let build_system_schema_version = 9

external open_ : string -> int -> (t, string) result = "llbuild_database_open"
external close : t -> unit = "llbuild_database_close"
external epoch : t -> (int, string) result = "llbuild_database_epoch"

external lookup_rule_result :
  t -> Build_key.t -> (Rule_result.t option, string) result
  = "llbuild_database_lookup_rule_result"

external keys : t -> (Build_key.t list, string) result = "llbuild_database_keys"

external keys_and_results :
  t -> ((Build_key.t * Rule_result.t) list, string) result
  = "llbuild_database_keys_and_results"

let open_ ~path ~schema_version = open_ path schema_version

let with_database ~path ~schema_version f =
  Result.map
    (fun database ->
      Fun.protect ~finally:(fun () -> close database) (fun () -> f database))
    (open_ ~path ~schema_version)

let entries database =
  Result.map
    (List.map (fun (key, result) -> { key; result }))
    (keys_and_results database)
