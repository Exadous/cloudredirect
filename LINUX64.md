# Linux build

Steam won't load a library built with your distro's normal compiler. Use the script, it builds against an old glibc sysroot with pinned dependencies.

## x86-64

```sh
scripts/build-linux64.sh
```

Needs clang, CMake, Ninja, make, ar, tar, Perl and Python 3.
Output: `build-steamrt64/cloud_redirect.so` and `build-steamrt64/cloud_redirect_cli`.

## ARM64

```sh
scripts/build-linux64.sh arm64
```

Cross-builds from an x86-64 machine. Also needs clang with the AArch64 target, `aarch64-linux-gnu-ld` and `llvm-ar`. With `qemu-aarch64-static` installed the tests run too.
Output: `build-arm64/cloud_redirect.so` and `build-arm64/cloud_redirect_cli`.

## Tests

The script runs the tests and an ABI check after each build. To only run the tests with your own compiler, configure with `-DCR_HOST_BUILD=ON`; that build won't work in Steam.

To check a Steam client before using it:

```sh
build-steamrt64/linux_kv64_resolver_tests /path/to/steamclient.so
build-steamrt64/linux_a64_resolver_tests /path/to/arm64/steamclient.so
```

## Flatpak app

CI builds `CloudRedirect-x86_64.flatpak` and `CloudRedirect-aarch64.flatpak` on every push. By hand, after the x86-64 build (for ARM, on an arm64 machine after `scripts/build-linux64.sh arm64`, stage with `scripts/stage-flatpak.sh build-arm64 aarch64`):

```sh
scripts/stage-flatpak.sh
flatpak-builder --user --force-clean --repo=repo flatpak/build-dir flatpak/org.cloudredirect.CloudRedirect.yml
flatpak build-bundle repo CloudRedirect-x86_64.flatpak org.cloudredirect.CloudRedirect
```

Needs `flatpak-builder` and the KDE 6.10 SDK (`flatpak install --user flathub org.kde.Sdk//6.10 org.kde.Platform//6.10`). Build on a native Linux filesystem, not a Windows or network mount.

Releases publish a signed Flatpak repository to GitHub Pages (`.github/workflows/flatpak-repo.yml`) and attach one bundle per architecture that updates from it. Signing needs the `FLATPAK_GPG_KEY` secret; its public key is `flatpak/cloudredirect.gpg`.

## Old 32-bit Steam

Configure with `-DLINUX_32BIT=ON` and build on an old distro (glibc 2.31 or older, GCC 12 with multilib).
