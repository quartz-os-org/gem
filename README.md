# gem

This repository owns the AppImage-style `.gem` bundle format, its packer,
and the planned application launcher, installation, and updates.

## Build and try it

On Linux, build with `make` using a C17 compiler. Packing and inspection
require `mksquashfs` and `unsquashfs` with zstd support. `make check` also
requires Python 3. Use `make install` to install the CLI, optionally with
`DESTDIR` and `PREFIX`.

```sh
make
mkdir -p build/example/bin
cc -std=c17 -o build/example/bin/hello examples/hello.c
cp examples/gem.scm build/example/gem.scm
build/gem pack build/example build/hello.gem
build/gem inspect build/hello.gem
make check
```

Pack a trusted staging directory. Put the output outside that directory.
The packer checks the manifest and entry files before building the image.
It publishes the completed file in one operation and refuses to replace
an existing file. Inspection reads the manifest from the image and does
not launch any application code.

For projects with an install target, `gem build` runs an explicit command
inside the project with `DESTDIR` set to a private staging directory. The
project supplies `gem.scm`. The install command supplies the app and its
private libraries. Use an installer you trust that honors `DESTDIR`.

```sh
build/gem build /path/to/project output.gem -- make install PREFIX=/usr
```

For that example, the manifest names `usr/bin/<app>` as an entry. The
tool does not copy libraries from the host automatically. Each project
stages its own dependencies and links to the published quartz interfaces
that the base provides.

## Format 1

A bundle is one SquashFS 4.0 filesystem compressed with zstd. It contains a
root-level `gem.scm`, the executables, and the app's private dependencies.
The manifest is one Lisp form read as data, with comments and quoted
strings. It is limited to 16 KiB.

```scheme
(gem
  (format 1)
  (id "org.quartz.hello")
  (version "0.1.0")
  (name "Hello")
  (entry "main" "bin/hello"))
```

The format, dotted lowercase app ID, app version, and display name are
required once each. Entry names are unique and there must be between one
and sixteen. An entry names an executable regular file by a normalized
path relative to the bundle root. Symlinks are rejected along entry paths.
The `format` field versions the container metadata separately from the
app's `version`. Unknown fields are rejected by format 1.

## Installation and open

- `gem install FILE.gem` validates and copies the complete file to
  `~/Applications`, then updates the per-user registration API. A
  conflicting bundle with the same app ID requires an explicit update
  decision. The installer preserves an already installed identical file.
- `gem open FILE.gem` opens a registered bundle directly. For an
  unregistered file, it asks to launch in place, install and launch, or
  cancel. In-place launch leaves the file unregistered. An outside copy
  skips the prompt only when its bytes match the installed bundle.
- `gem watch` registers valid files dropped directly into `~/Applications`
  and removes stale registrations. `gem rescan` performs one reconciliation.
  Multiple files claiming the same ID are excluded until the conflict is
  resolved.

Desktop sessions enumerate and watch registrations through libquartz.
The GNOME prompt, MIME handler, autostart, and application entries belong to
the [GNOME adapter](https://github.com/quartz-os-org/quartz-system/tree/main/patches/gnome-gem).

The local manager passes the absolute bundle path, app ID, and relative
entry point to `quartz-gem-runner`. The deployment supplies the runner
and its corundum confinement policy. A development runner can be selected
with `QUARTZ_GEM_RUNNER`. The GNOME preview uses a runner limited to the
checksum of the test Console bundle.

## Remote installation preview

With the official public key configured, run `gem install console` to
install from vein or `gem install ./Console.gem` to install locally.
`gem remove console` removes the installed bundle and updates the
registry. Use the full app ID if a short name is ambiguous. If more than
one version matches, give the version explicitly.

`gem-remote` installs an exact version for the running architecture:

```sh
gem-remote --repository https://example.org/gems --key official-public.pem org.quartz.gcc 14.2.0
```

The remote serves `index.json` and its detached Ed25519 signature
`index.sig`. Obtain the public key through a trusted channel before using
the remote. The catalog format is `quartz-gem-remote-1`; each release lists
`id`, `version`, `arch`, `url`, `size`, and `sha256`. The client verifies the
signature and download, checks the bundle identity, and passes the file to
`gem install`. HTTPS works for hosted remotes, and file URLs allow offline
testing. The preview requires Python 3.11 or later, curl, and OpenSSL.
Pass `--download FILE.gem` to save the verified bundle for offline image
assembly without registering it in the build account.

On Debian x86-64, build and test the initial compiler bundle with:

```sh
sh examples/pack-gcc-preview.sh build/gem build/gcc-preview.gem
sh examples/check-gcc-remote.sh build/gem build/gcc-preview.gem
```

The preview bundles the GCC driver, compiler passes, assembler, linker,
and private tool dependencies. It uses the development host's glibc.
The test builds a freestanding C executable; hosted C builds still need
the target's libc headers and startup objects. Source association, key
rotation, and automatic updates are future work.

The official vein catalog serves the x86-64 preview as
`org.quartz.gcc` version `14.2.0`. Install it with `gem install gcc`
and remove it with `gem remove gcc`. The release includes the exact
Debian source package references listed in
[`gcc-preview-sources.tsv`](examples/gcc-preview-sources.tsv).

[quartz project index](https://github.com/quartz-os-org/quartz)
