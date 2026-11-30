# gem

This repository owns the proposed AppImage-style `.gem` bundle format,
the packer, and app installation and updates. Each gem carries a Lisp
manifest, executables, and any private dependencies. The launcher reads
the manifest as data.

Run a local gem directly or install it under `~/Applications`. A
repository distributes the same file used for an offline install.
Attaching or detaching a repository changes the installation's update
source. An app can declare a subsystem requirement, and the system manager
installs the subsystem.

[quartz project index](https://github.com/quartz-os-org/quartz)
