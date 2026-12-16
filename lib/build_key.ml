type t =
  | Command of string
  | Custom_task of { name : string; data : string }
  | Directory_contents of string
  | Filtered_directory_contents of { path : string; filters : string list }
  | Directory_tree_signature of { path : string; filters : string list }
  | Directory_tree_structure_signature of {
      path : string;
      filters : string list;
    }
  | Node of string
  | Stat of string
  | Target of string
  | Unknown of string

external to_data : t -> string = "llbuild_build_key_to_data"
external of_data : string -> t = "llbuild_build_key_of_data"

let equal = ( = )
let compare = Stdlib.compare
let hash = Hashtbl.hash

let to_string = function
  | Command name -> "command:" ^ name
  | Custom_task { name; _ } -> "custom-task:" ^ name
  | Directory_contents path -> "directory-contents:" ^ path
  | Filtered_directory_contents { path; _ } ->
      "filtered-directory-contents:" ^ path
  | Directory_tree_signature { path; _ } -> "directory-tree-signature:" ^ path
  | Directory_tree_structure_signature { path; _ } ->
      "directory-tree-structure-signature:" ^ path
  | Node path -> "node:" ^ path
  | Stat path -> "stat:" ^ path
  | Target name -> "target:" ^ name
  | Unknown data -> "unknown:" ^ String.escaped data
