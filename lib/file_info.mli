(** Status information about a file, as llbuild records it.

    llbuild compares these fields to decide whether a file changed. It never
    interprets the timestamp, so a custom file system may encode time however it
    likes as long as it changes whenever the file does. *)

type timestamp = { seconds : int64; nanoseconds : int }

type t = {
  device : int64;
  inode : int64;
  mode : int;  (** The mode bits, as reported by stat(2). *)
  size : int64;
  modification_time : timestamp;
}

val missing : t
(** The information llbuild uses for a file that does not exist: every field
    zero. *)

val is_missing : t -> bool
(** Checks whether the given information describes a missing file.

    @param info: The file information to check
    @return true if every field is zero *)
