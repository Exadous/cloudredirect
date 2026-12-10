#!/usr/bin/env bash
# Isolated, repeatable 64-bit build against glibc 2.31.
#   scripts/build-linux64.sh          x86-64 (Steam Runtime clients)
#   scripts/build-linux64.sh arm64    AArch64 (native ARM64 Steam clients)
set -euo pipefail
cd -- "$(dirname -- "$0")/.."
cr_root="$PWD"
cr_jobs="${CR_BUILD_JOBS:-4}"
case "${1:-x86_64}" in
    x86_64|x64|amd64)
        cr_triple=x86_64-linux-gnu
        cr_deps="$cr_root/build-deps"
        cr_packages=scripts/linux64-packages.json
        cr_toolchain="$cr_root/cmake/linux64-steamrt.cmake"
        cr_openssl_target=linux-x86_64
        cr_build=build-steamrt64
        cr_abi_arch=x86_64
        ;;
    arm64|aarch64)
        cr_triple=aarch64-linux-gnu
        cr_deps="$cr_root/build-deps/arm64"
        cr_packages=scripts/linux-arm64-packages.json
        cr_toolchain="$cr_root/cmake/linux-arm64.cmake"
        cr_openssl_target=linux-aarch64
        cr_build=build-arm64
        cr_abi_arch=aarch64
        ;;
    *)
        echo "usage: $0 [x86_64|arm64]" >&2
        exit 2
        ;;
esac
# Source archives are shared between architectures.
cr_downloads="$cr_root/build-deps/downloads"
mkdir -p "$cr_downloads" "$cr_deps/sysroot"
CR_DEPS="$cr_deps" CR_DOWNLOADS="$cr_downloads" CR_PACKAGES="$cr_packages" python3 - <<'PY'
import hashlib
import json
import os
from pathlib import Path
import subprocess
import urllib.request

root = Path(os.environ['CR_DEPS']).resolve()
downloads = Path(os.environ['CR_DOWNLOADS']).resolve()
sysroot = root / 'sysroot'
packages_file = Path(os.environ['CR_PACKAGES'])
sysroot_stamp = sysroot / '.sysroot.stamp'
expected_stamp = hashlib.sha256(packages_file.read_bytes()).hexdigest()

if not (sysroot_stamp.exists() and (sysroot / 'usr').is_dir() and
        sysroot_stamp.read_text().strip() == expected_stamp):
    for package in json.loads(packages_file.read_text()):
        archive = downloads / Path(package['Filename']).name
        if not archive.exists():
            base_url = package.get('BaseURL', 'https://deb.debian.org/debian/')
            urllib.request.urlretrieve(base_url + package['Filename'], archive)
        if hashlib.sha256(archive.read_bytes()).hexdigest() != package['SHA256']:
            raise SystemExit(f'Checksum mismatch: {archive}')
        unpack = subprocess.Popen(['ar', 'p', str(archive), 'data.tar.xz'], stdout=subprocess.PIPE)
        subprocess.run(['tar', '-xJf', '-', '-C', str(sysroot)], stdin=unpack.stdout, check=True)
        unpack.stdout.close()
        if unpack.wait():
            raise SystemExit(f'Failed to extract {archive}')

    # Resolve absolute loader links inside the extracted sysroot.
    for path in sysroot.rglob('*'):
        if path.is_symlink() and os.readlink(path).startswith('/'):
            target = str(sysroot) + os.readlink(path)
            path.unlink()
            path.symlink_to(os.path.relpath(target, path.parent))
    sysroot_stamp.write_text(expected_stamp + '\n')

sources = [
    ('https://www.openssl.org/source/openssl-3.5.4.tar.gz', 'openssl.tar.gz',
     '967311f84955316969bdb1d8d4b983718ef42338639c621ec4c34fddef355e99',
     root / 'static/lib/libcrypto.a'),
    ('https://curl.se/download/curl-8.23.0.tar.xz', 'curl.tar.xz',
     '8dadd7d2536a314f982ad05a651b713f426bf7d02cc2c76cffb9796f2218e6c5',
     root / 'static/lib/libcurl.a'),
]
for url, filename, digest, built_lib in sources:
    if built_lib.exists():
        continue
    archive = downloads / filename
    if not archive.exists():
        urllib.request.urlretrieve(url, archive)
    if hashlib.sha256(archive.read_bytes()).hexdigest() != digest:
        raise SystemExit(f'Checksum mismatch: {archive}')
PY
cr_cc="clang --target=$cr_triple --sysroot=$cr_deps/sysroot --gcc-toolchain=$cr_deps/sysroot/usr"
# Cross builds need an archiver that understands the target objects.
cr_ar_env=()
if [[ "$cr_triple" != x86_64-linux-gnu ]]; then
    cr_llvm_ar="$(command -v llvm-ar || compgen -c llvm-ar- | sort -V | tail -n1 || true)"
    [[ -n "$cr_llvm_ar" ]] || { echo "llvm-ar is required for $cr_triple" >&2; exit 1; }
    cr_ar_env=(AR="$cr_llvm_ar" RANLIB="${cr_llvm_ar/llvm-ar/llvm-ranlib}")
    cr_curl_host=(--host="$cr_triple")
else
    cr_curl_host=()
fi
if [[ ! -f "$cr_deps/static/lib/libcrypto.a" ]]; then
    mkdir -p "$cr_deps/openssl-src"
    tar -xzf "$cr_downloads/openssl.tar.gz" --strip-components=1 -C "$cr_deps/openssl-src"
    (
        cd "$cr_deps/openssl-src"
        env "${cr_ar_env[@]}" CC="$cr_cc" ./Configure "$cr_openssl_target" \
            no-shared no-tests no-module -fPIC \
            --prefix="$cr_deps/static" --libdir=lib > ../openssl-configure.log 2>&1
        make -j"$cr_jobs" "${cr_ar_env[@]}" > ../openssl-build.log 2>&1
        make install_sw > ../openssl-install.log 2>&1
    )
fi
if [[ ! -f "$cr_deps/static/lib/libcurl.a" ]]; then
    mkdir -p "$cr_deps/curl-src"
    tar -xJf "$cr_downloads/curl.tar.xz" --strip-components=1 -C "$cr_deps/curl-src"
    (
        cd "$cr_deps/curl-src"
        env "${cr_ar_env[@]}" CC="$cr_cc" CPPFLAGS="-I$cr_deps/static/include" \
        LDFLAGS="-L$cr_deps/static/lib -Wl,-rpath-link,$cr_deps/sysroot/lib/$cr_triple" \
        LIBS='-ldl -lpthread' PKG_CONFIG=/bin/false \
        ./configure "${cr_curl_host[@]}" --prefix="$cr_deps/static" --disable-shared --enable-static --with-pic \
            --disable-docs --disable-manual --with-ca-bundle=/etc/ssl/certs/ca-certificates.crt --with-openssl="$cr_deps/static" \
            --without-zlib --without-libpsl --without-zstd --without-brotli --without-libidn2 \
            --without-nghttp2 --without-libssh2 --without-librtmp --without-ngtcp2 --without-quiche \
            --disable-ldap --disable-ldaps --disable-ftp --disable-file --disable-dict \
            --disable-telnet --disable-tftp --disable-imap --disable-pop3 --disable-smtp \
            --disable-smb --disable-gopher --disable-mqtt > ../curl-configure.log 2>&1
        make -j"$cr_jobs" > ../curl-build.log 2>&1
        make install > ../curl-install.log 2>&1
    )
fi
cmake -S . -B "$cr_build" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$cr_toolchain" \
    -DCMAKE_BUILD_TYPE="${CR_BUILD_TYPE:-Release}" -DLINUX_32BIT=OFF \
    -DCR_DEPS_PREFIX="$cr_deps/static"
cmake --build "$cr_build" -j"$cr_jobs"
ctest --test-dir "$cr_build" --output-on-failure
python3 scripts/check-linux64-abi.py "$cr_build/cloud_redirect.so" --cli "$cr_build/cloud_redirect_cli" \
    --arch "$cr_abi_arch"
