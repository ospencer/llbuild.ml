let () =
  let database_path = Filename.temp_file "static-test" ".db" in
  Sys.remove database_path;
  let epoch = Llbuild_probe.database_epoch database_path in
  Sys.remove database_path;
  Printf.printf "%s\nC API version %d\ndatabase epoch %Ld\n"
    (Llbuild_probe.full_version ())
    (Llbuild_probe.api_version ())
    epoch
