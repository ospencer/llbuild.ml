type rule = { name : string; variables : (string * string) list }

type statement = {
  rule : rule;
  command : string;
  description : string;
  explicit_inputs : string list;
  implicit_inputs : string list;
  order_only_inputs : string list;
  outputs : string list;
  variables : (string * string) list;
  generator : bool;
  restat : bool;
}

type manifest = { statements : statement list; default_targets : string list }

external load : string -> string -> (manifest, string) result
  = "llbuild_ninja_load"

let load ?(working_directory = Sys.getcwd ()) filename =
  load filename working_directory
