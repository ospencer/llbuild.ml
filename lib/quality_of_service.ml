type t = Default | User_initiated | Utility | Background

external get : unit -> int = "llbuild_get_quality_of_service"
external set : int -> unit = "llbuild_set_quality_of_service"

let of_code = function
  | 1 -> User_initiated
  | 2 -> Utility
  | 3 -> Background
  | _ -> Default

let code = function
  | Default -> 0
  | User_initiated -> 1
  | Utility -> 2
  | Background -> 3

let get () = of_code (get ())
let set level = set (code level)
