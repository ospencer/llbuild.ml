(** Keys identifying the rules of the build system.

    Each constructor corresponds to one llbuild build key kind. Keys are plain
    OCaml values; they are converted to llbuild's representation only when they
    cross into llbuild. *)

type t =
  | Command of string  (** A command, by name. *)
  | Custom_task of { name : string; data : string }
      (** A task handled by the custom command of a tool, with arbitrary binary
          data. *)
  | Directory_contents of string  (** The contents of a directory. *)
  | Filtered_directory_contents of { path : string; filters : string list }
      (** The contents of a directory, excluding entries matching the given
          patterns. *)
  | Directory_tree_signature of { path : string; filters : string list }
      (** A signature of a complete directory tree. *)
  | Directory_tree_structure_signature of {
      path : string;
      filters : string list;
    }  (** A signature of the structure of a directory tree. *)
  | Node of string  (** A node: a file, directory, or virtual node. *)
  | Stat of string  (** The status of a path, without looking at contents. *)
  | Target of string  (** A target, by name. *)
  | Unknown of string
      (** A key of a kind these bindings do not know, as its raw encoding. *)

val to_data : t -> string
(** Encodes a key in llbuild's binary key format.

    @param key: The key to encode
    @return The encoded key, as stored in a build database *)

val of_data : string -> t
(** Decodes a key from llbuild's binary key format.

    @param data: The encoded key
    @return The decoded key, or Unknown if its kind is not recognized *)

val equal : t -> t -> bool
val compare : t -> t -> int
val hash : t -> int

val to_string : t -> string
(** Renders a key for humans, such as in a log message. *)
