(** A loader for Ninja manifests, using llbuild's Ninja parser.

    Variables are expanded by the loader, so a statement's command and
    description are final. Variable lists come in no particular order. *)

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

val load : ?working_directory:string -> string -> (manifest, string) result
(** Loads a Ninja manifest along with any files it includes.

    @param working_directory:
      The directory relative paths are resolved against, defaulting to the
      current directory
    @param filename: The manifest to load
    @return The manifest, or the errors the parser reported *)
