(** Read access to an llbuild build database.

    A database records, for every rule a build system ran, the value it produced
    and the rules it depended on. Keys and dependencies are decoded as build
    system keys; a database written by Engine with arbitrary keys decodes them
    as Build_key.Unknown where they do not parse. *)

type t

module Rule_result : sig
  type t = {
    value : string;
        (** The encoded value; decode build system values with
            Build_value.of_data. *)
    signature : int64;  (** The signature of the rule that produced it. *)
    computed_at : int;  (** The build iteration the value last changed in. *)
    built_at : int;
        (** The build iteration the rule last ran or was checked in. *)
    started_at : float;
        (** When the rule started, in seconds since a reference time. *)
    finished_at : float;
        (** When the rule finished, in seconds since a reference time. *)
    dependencies : Build_key.t list;
  }
end

type entry = { key : Build_key.t; result : Rule_result.t }

val build_system_schema_version : int
(** The schema version of the databases Build_system writes, for opening them
    here. *)

val open_ : path:string -> schema_version:int -> (t, string) result
(** Opens an existing build database. A database whose schema version differs
    from the given one is not recreated; opening it fails instead.

    @param path: The path of the database file
    @param schema_version:
      The client schema version the database was written with
    @return The database, or an error message *)

val close : t -> unit
(** Closes a database. Closing it again has no effect. A database that is never
    closed is closed when it is garbage collected. *)

val with_database :
  path:string -> schema_version:int -> (t -> 'a) -> ('a, string) result
(** Opens a database, applies the given function to it, and closes it
    afterwards, even if the function raises.

    @param path: The path of the database file
    @param schema_version:
      The client schema version the database was written with
    @return
      The function's result, or an error message if the database could not be
      opened *)

val epoch : t -> (int, string) result
(** Gets the current build iteration of the database.

    @raise Invalid_argument: When the database is closed *)

val lookup_rule_result :
  t -> Build_key.t -> (Rule_result.t option, string) result
(** Looks up the stored result of a rule.

    @param database: The database to search
    @param key: The key of the rule
    @return
      The stored result, None if the database has no result for the key, or an
      error message
    @raise Invalid_argument: When the database is closed *)

val keys : t -> (Build_key.t list, string) result
(** Lists the keys of every rule stored in the database.

    @raise Invalid_argument: When the database is closed *)

val entries : t -> (entry list, string) result
(** Lists every rule stored in the database along with its result.

    @raise Invalid_argument: When the database is closed *)
