module File_info = File_info
module Build_key = Build_key
module Build_value = Build_value
module Database = Database
module Engine = Engine
module Build_system = Build_system
module Ninja = Ninja
module Quality_of_service = Quality_of_service

external version : unit -> string = "llbuild_version"
external api_version : unit -> int = "llbuild_api_version"

module Tracing = struct
  external enable : unit -> unit = "llbuild_enable_tracing"
  external disable : unit -> unit = "llbuild_disable_tracing"
end
