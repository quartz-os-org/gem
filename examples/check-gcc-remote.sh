#!/bin/sh
# Exercise signed catalog installation and the bundled GCC compiler and linker.
set -eu

gem=$(realpath "${1:?Usage: check-gcc-remote.sh GEM GCC.gem}")
bundle=$(realpath "${2:?Provide the GCC gem}")
example=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
workspace=$(mktemp -d)
trap 'rm -rf -- "$workspace"' EXIT
export HOME="$workspace/home"
export XDG_STATE_HOME="$HOME/.local/state"
mkdir -p "$HOME"

version=$("$gem" inspect "$bundle" | sed -n 's/^version: //p')
openssl genpkey -algorithm Ed25519 -out "$workspace/signing.pem"
openssl pkey -in "$workspace/signing.pem" -pubout -out "$workspace/trusted.pem"

python3 - "$workspace/index.json" "$bundle" "$version" <<'PY'
import hashlib
import json
import platform
import sys
from pathlib import Path

destination, bundle = map(Path, sys.argv[1:3])
with bundle.open("rb") as stream:
    digest = hashlib.file_digest(stream, "sha256").hexdigest()
destination.write_text(json.dumps({
    "format": "quartz-gem-remote-1",
    "releases": [{
        "id": "org.quartz.gcc",
        "version": sys.argv[3],
        "arch": platform.machine(),
        "sha256": digest,
        "size": bundle.stat().st_size,
        "url": bundle.as_uri(),
    }],
}))
PY
openssl pkeyutl -sign -inkey "$workspace/signing.pem" -rawin \
    -in "$workspace/index.json" -out "$workspace/index.sig"

install_remote() {
    python3 "$example/../gem-remote" --gem "$gem" \
        --repository "file://$workspace" --key "$workspace/trusted.pem" \
        org.quartz.gcc "$version"
}
install_remote
set -- "$HOME"/Applications/*.gem
test "$#" -eq 1
cmp "$bundle" "$1"
unsquashfs -quiet -no-progress -processors 1 -d "$workspace/payload" "$1"

# Build and execute a freestanding x86-64 program using the installed bundle.
cat > "$workspace/test.c" <<'EOF'
void _start(void)
{
    __asm__ volatile ("syscall" : : "a"(60L), "D"(0L) : "rcx", "r11", "memory");
    __builtin_unreachable();
}
EOF
"$workspace/payload/bin/gcc" -nostdlib -static -o "$workspace/test" "$workspace/test.c"
"$workspace/test"

# A modified catalog cannot install, even when the referenced bundle is valid.
printf '\n' >> "$workspace/index.json"
if install_remote; then
    echo "Modified catalog was accepted" >&2
    exit 1
fi
echo "Signed remote installation and GCC compile/link checks passed."
