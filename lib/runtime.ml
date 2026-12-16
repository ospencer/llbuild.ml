let () =
  Callback.register "llbuild.capture_failure" (fun exn ->
      (exn, Printexc.get_raw_backtrace ()))

let main_thread = Thread.self ()

let reraise = function
  | None -> ()
  | Some (exn, backtrace) -> Printexc.raise_with_backtrace exn backtrace
