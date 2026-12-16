type t =
  | Invalid
  | Virtual_input
  | Existing_input of File_info.t
  | Missing_input
  | Directory_contents of { info : File_info.t; contents : string list }
  | Directory_tree_signature of int64
  | Directory_tree_structure_signature of int64
  | Stale_file_removal of string list
  | Missing_output
  | Failed_input
  | Successful_command of File_info.t list
  | Failed_command
  | Propagated_failure_command
  | Cancelled_command
  | Skipped_command
  | Target
  | Filtered_directory_contents of string list
  | Successful_command_with_output_signature of {
      outputs : File_info.t list;
      signature : int64;
    }

external to_data : t -> string = "llbuild_build_value_to_data"
external of_data : string -> t = "llbuild_build_value_of_data"

let equal = ( = )
