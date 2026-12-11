# Linux x86-64 Steam client support

For Steam's `steamrt64` client, the library and CLI must both target x86-64. The legacy i386 build remains available with `LINUX_32BIT=ON`.

## Build for Steam Runtime

Run `scripts/build-linux64.sh` from the repository root. The script downloads checksum-pinned dependencies into `build-deps/` and builds against a glibc 2.31 sysroot. Required host tools are clang, CMake, Ninja, make, ar, tar, Perl and Python 3. Output files are `build-steamrt64/cloud_redirect.so` and `build-steamrt64/cloud_redirect_cli`.

Don't build the x86-64 library with a plain `cmake` on your own distro. A library built with the host compiler and libraries can fail to load in Steam or keep Steam from starting, so CMake stops unless the Steam Runtime toolchain (`cmake/linux64-steamrt.cmake`, used by the script) is set. `-DCR_HOST_BUILD=ON` allows a host build for running the tests only. The first lines of `~/.config/CloudRedirect/cloud_redirect.log` show which toolchain built the loaded library, and host builds also log a warning.

The script links curl, OpenSSL and libstdc++ privately. Every Steam Runtime build runs `scripts/check-linux64-abi.py`, which checks the resulting ELF architecture, symbol-version requirements, loader support for relocation formats and CLI export before deployment. The tested library requires GLIBC 2.30.

## Flatpak packaging

Run `scripts/stage-flatpak.sh` after the isolated build. It validates both ELF files and their symbol versions before copying them into the existing Flatpak manifest inputs. Then run `flatpak-builder --force-clean flatpak/build-dir flatpak/org.cloudredirect.CloudRedirect.yml` with the KDE 6.10 SDK installed.

The UI checks the library and CLI against the installed SLSsteam architecture during deployment and updates. Deployment status describes the installed files. Hook initialization is reported by Steam at startup. Native file replacements use atomic per-file commits.

## Steam launcher

Headcrab selects its CloudRedirect launcher when its installer finds `DisableCloud: no`. With a recognized native CloudRedirect launcher pointing to the deployed library, Setup installs the binaries and leaves the launcher to Headcrab. The **Configured** status describes the launcher on disk. Restart Steam and check that the client process maps both CloudRedirect and SLSsteam to confirm loading.

**Repair Steam Launcher** remains available for recognized SLSsteam-only native launchers. It adds a reversible block and preserves existing preload entries. Unknown or custom launchers and Steam Flatpak launchers retain their own launch integration.

Steam can restore its packaged `steam.sh` during an update. If that happens, deployed files may still be present even though Steam no longer loads them. When you manage your own launcher, set `LD_PRELOAD` in the command that starts Steam and retain existing preload entries and any `LD_AUDIT` setting.

Headcrab's experimental `halfbaked` branch installs the Preview 3 Flatpak and selects the appropriate launcher. Open Setup and deploy the x86-64 library and CLI from the app after installation. The older Headcrab installer can download i386 binaries, so check the deployed architecture after running it.

Preview 4 installations keep their existing managed block when updating CloudRedirect. If Headcrab later replaces the wrapper with its CloudRedirect version, use Refresh in Setup. A matching Headcrab launcher shows as configured and the app will leave it in place. Avoid adding a second preload line by hand. If removing CloudRedirect before switching launchers, Setup restores the original wrapper for blocks it still owns.

## Runtime changes

The x86-64 path resolves protobuf helpers and KeyValues functions through unique instruction signatures. It uses pointer-width vtables, the SysV bool/size_t calling conventions and the current CAppInfoCache tree layout. Anonymous BSS mappings are included and clipped to the ELF image boundary. Missing or ambiguous required signatures stop initialization before hook installation.

Hooks pass through to Steam until initialization completes. Failed initialization disables interception and removes recorded vtable and optional observer patches. Page permissions are saved per page and restored after each patch. Cleanup failures retain their state for retry and are reported explicitly.

The launcher keeps `LD_PRELOAD` for Steam's pressure-vessel handoff. A launcher that exits before mapping `steamclient.so` cancels its wait during shutdown. The x86-64 transport resolver requires a single vtable candidate with all three hook entries in executable mappings. RemoteStorage discovery accepts an existing SLSsteam entry detour.

If Steam Runtime has no `notify-send`, CloudRedirect can send the startup notification through the deployed CLI and the runtime's `libnotify`.

On Linux, AutoCloud looks for a Proton prefix in the library containing the game's app manifest. This covers mounted external libraries whose paths appear in `libraryfolders.vdf`. The Steam client and host CLI need access to that mount.

Legacy i386 GamesPlayed/LivePlaytime inline observers are skipped on x86-64. Automatic playtime capture needs a separate port. Save synchronization runs independently.

## Linux ARM64 (native arm64 Steam client)

Some ARM handhelds run Valve's native arm64 client (`steamrtarm64/steam`). It needs an arm64 library, built with `scripts/build-linux64.sh arm64`. The script cross-builds from an x86-64 host against an arm64 glibc 2.31 sysroot (dependencies in `build-deps/arm64/`) and writes `build-arm64/cloud_redirect.so` and `build-arm64/cloud_redirect_cli`. It needs clang with the AArch64 target, `aarch64-linux-gnu-ld` (binutils-aarch64-linux-gnu) and `llvm-ar`. With `qemu-aarch64-static` installed, the tests run under emulation as part of the build. The ABI check also verifies the ELF machine type.

Add the library to `LD_PRELOAD` in the environment that starts the client, next to SLSsteam's `LD_AUDIT`, and set SLSsteam's `DisableCloud: no`. This client runs on the host without pressure-vessel, so the library removes itself from `LD_PRELOAD` when it loads in the client. Steam's web helpers then start without it.

The arm64 path uses the same vtable and RTTI discovery as x86-64. `src/platform/linux/a64_resolver.h` finds the protobuf helpers, KeyValues setters and the playtime writer with masked instruction patterns. It finds ReadConfigU64, the engine global and the CAppInfoCache offset by tracking the registers of the `"quota"` lookup. The GOT slot only has to be readable, because it is read-only after RELRO. RemoteStorage discovery accepts SLSsteam's 16-byte arm64 entry detour (`ldr x17, #8; ret x17`). Live playtime updates work as on x86-64. The legacy GamesPlayed observer is skipped.

## Verification

The isolated build runs CTest for the pending-operation journal, resolver rejection cases, corrupt tree pointers, concurrent protobuf calls, launcher exit and external Proton library paths. Native builds with Qt Core also test architecture validation, failed file replacements and repair of an incomplete CLI installation via the deployer.

The Linux workflow builds x86-64, i386 and arm64 libraries and runs their tests on each pull request. The arm64 job cross-builds with `scripts/build-linux64.sh arm64` and runs the tests under QEMU. It also builds the Qt UI and produces Steam-compatible native artifacts. These jobs do not require a Steam account or cloud credentials.

For an installed Steam client, run the additional read-only probes with its absolute `steamclient.so` path and the Steam library directory in `LD_LIBRARY_PATH`.

```sh
build-steamrt64/linux_kv64_resolver_tests /path/to/steamrt64/steamclient.so
LD_LIBRARY_PATH=/path/to/steamrt64 build-steamrt64/linux_vtable_probe /path/to/steamrt64/steamclient.so
LD_LIBRARY_PATH=/path/to/steamrt64 build-steamrt64/linux64_steam_protobuf_smoke /path/to/steamrt64/steamclient.so
```

These probes passed against Steam builds 1792618285 and 1794536281.

For the arm64 client, `linux_a64_resolver_tests` takes an arm64 `steamclient.so` path and runs on any 64-bit host. `linux_vtable_probe` from the arm64 build runs on the device. Both passed against the arm64 client 1792618285 and the client in `linuxarm64/`.

```sh
build-arm64/linux_a64_resolver_tests /path/to/steamrtarm64/steamclient.so
LD_LIBRARY_PATH=/path/to/steamrtarm64 build-arm64/linux_vtable_probe /path/to/steamrtarm64/steamclient.so
``` The protobuf test creates and round-trips an actual cloud request in a separate process. It selects its test vtable address only after matching the ELF SHA-256 and also checks that vtable's RTTI before calling it. Production resolution uses the same signatures for both builds.

On Arch Linux, a Gamescope 3.17 session with and without Steam integration started an isolated Steam Runtime 4 container and ran the matching CLI. The compositor exited abnormally after the child finished, including in control runs without the preload. This does not establish the cause of the SteamOS report.

Live validation on Arch Linux with SLSsteam confirmed downloads and an upload on 1792618285. On 1794536281, Steam's normal startup activated both hook sets and served cloud file downloads. Upload and conflict handling were not exercised on that build. A Lenovo Legion Go S user reported that a manual preload reached the client in SteamOS Desktop and Gaming Mode, including after reboot. The managed launcher change and notification fallback still need SteamOS device testing. A live legacy i386 Steam session remains unverified. [Device report](https://github.com/crghofficial/cloudredirect/issues/5#issuecomment-7062676468) The Flatpak preview was installed and launched in isolation. Future clients may need ABI verification when Valve changes internal layouts.
