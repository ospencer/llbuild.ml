# llbuild.ml

OCaml bindings for [llbuild](https://github.com/swiftlang/swift-llbuild), a low-level build system.

## Overview

llbuild.ml binds llbuild's C API (API version 22) through hand-written C stubs. Callbacks may arrive on any of llbuild's threads; the stubs register those threads with the OCaml runtime and take the runtime lock around every callback, and every blocking call releases the runtime lock so other OCaml threads keep running. An exception raised by a callback stops the build and is re-raised by the call that started it.

### Supported platforms

- macOS
- Linux
- Windows (mingw64)

### Build requirements

- OCaml >= 4.14
- CMake
- Clang (macOS/Linux) or MinGW (Windows)
- ncurses (macOS/Linux)

## Usage

The core engine computes string values for string keys, rebuilding only what changed when given a database:

```ocaml
open Llbuild

let lookup_rule = function
  | "greeting" ->
      Engine.Rule.make (fun () ->
          Engine.Task.make (fun task ->
              Engine.Task_interface.complete task "hello"))
  | key ->
      Engine.Rule.make (fun () ->
          let greeting = ref "" in
          Engine.Task.make
            ~start:(fun task ->
              Engine.Task_interface.request task ~key:"greeting" ~input_id:0)
            ~provide_value:(fun _ ~input_id:_ value -> greeting := value)
            (fun task ->
              Engine.Task_interface.complete task (!greeting ^ ", " ^ key)))

let () =
  Engine.with_engine lookup_rule (fun engine ->
      match Engine.build engine "world" with
      | Ok value -> print_endline value
      | Error { errors; _ } -> List.iter prerr_endline errors)
```

The build system runs commands over files. A description can be built in memory, and commands can be implemented in OCaml:

```ocaml
open Llbuild

let tool =
  Build_system.Tool.make (fun _name ->
      Some
        (Build_system.External_command.make
           (Blocking
              (fun command _interface ->
                print_endline (Build_system.Command.name command);
                Build_system.Execution_result.succeeded))))

let () =
  let delegate =
    {
      Build_system.default_delegate with
      lookup_tool = (function "ocaml" -> Some tool | _ -> None);
    }
  in
  let populate description =
    let open Build_system.Description in
    ignore (add_command description ~name:"hello" ~tool:"ocaml"
              ~outputs:[ "<hello>" ] ());
    add_target description ~name:"all" ~nodes:[ "<hello>" ]
  in
  Build_system.with_build_system
    (Build_system.create ~database_path:"build.db" ~delegate populate)
    (fun system -> ignore (Build_system.build ~target:"all" system))
```

## API

- `Llbuild.Engine`: the core engine, with rules, tasks and database-backed incremental builds
- `Llbuild.Build_system`: the build system, with in-memory descriptions, custom tools and commands, process spawning, a pluggable file system, and cancellation
- `Llbuild.Build_key` and `Llbuild.Build_value`: the build system's keys and values
- `Llbuild.Database`: read access to a build database
- `Llbuild.Ninja`: a Ninja manifest loader
- `Llbuild.Quality_of_service` and `Llbuild.Tracing`

## Testing

```sh
esy test
```
