#!/bin/sh
# Stage the Debian x86-64 GCC driver, compiler passes, and binutils for the preview.
set -eu

gem=$(realpath "${1:?Usage: pack-gcc-preview.sh GEM OUTPUT.gem}")
output=$(realpath -m "${2:?Provide an output .gem path}")
target=$(gcc -dumpmachine)
version=$(gcc -dumpfullversion)
test "$target" = x86_64-linux-gnu
major=${version%%.*}
stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
mkdir -p "$stage/bin" "$stage/libexec" "$stage/lib"

cp -L "$(command -v gcc)" "$stage/libexec/gcc"
for tool in as ld; do
    cp -L "$(command -v "$tool")" "$stage/libexec/$tool"
done
for tool in cc1 collect2; do
    cp -L "$(gcc -print-prog-name="$tool")" "$stage/libexec/$tool"
done
compiler_dir=$(dirname "$(gcc -print-libgcc-file-name)")
cp -a "$compiler_dir/include" "$stage/libexec/include"
cp -L "$compiler_dir/libgcc.a" "$compiler_dir/libgcc_eh.a" "$stage/libexec/"
cp -L "$compiler_dir/liblto_plugin.so" "$stage/libexec/"
cp -L "$(gcc -print-prog-name=lto-wrapper)" "$stage/libexec/"
cp -L "$(gcc -print-prog-name=lto1)" "$stage/libexec/"

# Bundle the tools' private shared dependencies. The preview supplies glibc.
for binary in "$stage"/libexec/*; do
    [ -f "$binary" ] || continue
    case "$binary" in *.a) continue ;; esac
    ldd "$binary" | awk '/=> \/.* \(/ {print $3}' | while IFS= read -r library; do
        case "${library##*/}" in
            libc.so.*|libm.so.*|libmvec.so.*|libpthread.so.*|libdl.so.*|librt.so.*) ;;
            *) cp -L "$library" "$stage/lib/" ;;
        esac
    done
done

cat > "$stage/bin/gcc" <<'EOF'
#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
LD_LIBRARY_PATH="$root/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export LD_LIBRARY_PATH
exec "$root/libexec/gcc" -B"$root/libexec/" "$@"
EOF
chmod 0755 "$stage/bin/gcc"

# Include the license notices supplied with the redistributed tools.
mkdir -p "$stage/share/licenses"
for package in "gcc-$major" "cpp-$major" binutils; do
    cp -L "/usr/share/doc/$package/copyright" "$stage/share/licenses/$package"
done

cat > "$stage/gem.scm" <<EOF
(gem
  (format 1)
  (id "org.quartz.gcc")
  (version "$version")
  (name "GCC")
  (entry "main" "bin/gcc"))
EOF
"$gem" pack "$stage" "$output"
