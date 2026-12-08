# CMoe-Counter

A lightweight visitor counter written in C, with a choice of SVG themes.

<div align=center> <a href="#"> <img src="https://counter.seku.su/cmoe?name=cmoe&theme=gb" /> </a> </div>

<details>
<summary>More themes</summary>

##### moebooru(mb)
![moebooru](https://counter.seku.su/cmoe?name=demo&theme=mb)

##### rule34(r34)
![Rule34](https://counter.seku.su/cmoe?name=demo&theme=r34)

##### rule34-big(r3b)
![Rule34](https://counter.seku.su/cmoe?name=demo&theme=r3b)

##### gelbooru(gb)
![Gelbooru](https://counter.seku.su/cmoe?name=demo&theme=gb)

##### nixie(nix)
![Nixie Tube](https://counter.seku.su/cmoe?name=demo&theme=nix)

##### mobius(mbs)
![Nixie Tube](https://counter.seku.su/cmoe?name=demo&theme=mbs)

</details>

## Installation

Install [simple-http-server](https://github.com/fumiama/simple-http-server) and
[simple-protobuf](https://github.com/fumiama/simple-protobuf), including its
transaction API, following their installation instructions. A C99 compiler and
CMake are required.

```sh
git clone https://github.com/fumiama/CMoe-Counter.git
cd CMoe-Counter
cmake -S . -B build
cmake --build build
cmake --install build
```

For a non-default simple-protobuf installation, pass
`-DSPB_ROOT=/path/to/prefix` to the configure command. The default installation
installs `cmoeditor`; use `build/cmoe` for the web server.

## Usage

Copy `cmoe` and the files in `assets` to the same web root, then run:

```sh
TOKEN=your-secret DATFILE=dat.sp simple-http-server -d port /path/to/web-root
```

`TOKEN` defaults to `fumiama` and `DATFILE` to `dat.sp`. Set a private token in
production. The bundled demo page uses the default token for registration.

Register a counter with `/cmoe?name=yourname&reg=your-secret`, then embed
`/cmoe?name=yourname&theme=mb` in an image. Names must be 1 to 63 bytes. Each
request displays the previous count and increments it; `demo` is reserved for
theme previews. Available themes are `mb`, `mbh`, `r34`, `r3b`, `gb`, `gbh`,
`asl`, `nix`, and `mbs`. The `mbs` theme also accepts a hexadecimal `color`
parameter.

Run `cmoeditor dat.sp` to inspect, add, or delete counters. Its interactive menu
lists the available commands; adding an existing name is rejected.

## Data safety

The server and editor use an exclusive advisory lock on `dat.sp.lock` and commit
updates by atomic replacement. Use the same data path for every process, on a
local filesystem that supports `flock` and atomic rename. The data file must be a
regular file without symbolic or hard links, and its directory must be trusted
and writable. Run writers as the same user, and have backup tools acquire the
same lock. Never remove or replace the lock file while a process is running.

Existing valid data files remain compatible. Stop all old server and editor
processes before upgrading, since they use a different locking protocol.
Interrupted writes may leave `dat.sp.tmp.*` files; remove them only while the
service is stopped. Corrupt records are rejected, not repaired automatically;
back up the file before recovery. A failed commit after replacement can leave
the new data visible with uncertain durability, so check the count before
retrying an increment.

## Tests

Run `./test.sh` to build and run the regression and locking tests. They use
temporary files and do not modify service data.

## Credits
*   [Moe-counter](https://github.com/journey-ad/Moe-counter)
*   [moebooru](https://github.com/moebooru/moebooru)
*   rule34.xxx NSFW
*   gelbooru.com NSFW
*   [Icons8](https://icons8.com/icons/set/star)
