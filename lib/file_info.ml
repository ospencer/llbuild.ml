type timestamp = { seconds : int64; nanoseconds : int }

type t = {
  device : int64;
  inode : int64;
  mode : int;
  size : int64;
  modification_time : timestamp;
}

let missing =
  {
    device = 0L;
    inode = 0L;
    mode = 0;
    size = 0L;
    modification_time = { seconds = 0L; nanoseconds = 0 };
  }

let is_missing info = info = missing
