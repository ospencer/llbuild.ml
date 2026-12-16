(** Values produced by the rules of the build system.

    Each constructor corresponds to one llbuild build value kind. *)

type t =
  | Invalid  (** No value; also what llbuild reports for an unknown kind. *)
  | Virtual_input  (** The value of a virtual input node. *)
  | Existing_input of File_info.t  (** An input file that exists. *)
  | Missing_input  (** An input file that does not exist. *)
  | Directory_contents of { info : File_info.t; contents : string list }
      (** The entries of a directory, with the directory's own information. *)
  | Directory_tree_signature of int64
      (** The signature of a directory tree's contents. *)
  | Directory_tree_structure_signature of int64
      (** The signature of a directory tree's structure. *)
  | Stale_file_removal of string list
      (** The files a stale file removal command knows about. *)
  | Missing_output  (** A command succeeded but did not produce an output. *)
  | Failed_input  (** An output whose producing command failed. *)
  | Successful_command of File_info.t list
      (** A command that succeeded, with information on each of its outputs. *)
  | Failed_command  (** A command that failed. *)
  | Propagated_failure_command
      (** A command skipped because one of its inputs failed. *)
  | Cancelled_command  (** A command that was cancelled. *)
  | Skipped_command  (** A command that was skipped. *)
  | Target  (** The value of a built target. *)
  | Filtered_directory_contents of string list
      (** The entries of a directory, after exclusion filters. *)
  | Successful_command_with_output_signature of {
      outputs : File_info.t list;
      signature : int64;
    }
      (** A command that succeeded, with an additional signature describing its
          outputs. *)

val to_data : t -> string
(** Encodes a value in llbuild's binary value format.

    @param value: The value to encode
    @return The encoded value, as stored in a build database *)

val of_data : string -> t
(** Decodes a value from llbuild's binary value format. The data must have been
    produced by llbuild, such as by to_data or read from a database; llbuild
    does not validate it.

    @param data: The encoded value
    @return The decoded value *)

val equal : t -> t -> bool
