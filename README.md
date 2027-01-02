# CloudRedirect (community fork)

Backs up your saves from non-owned AppIDs to your own cloud.

This is a fork of [crghofficial/cloudredirect](https://github.com/crghofficial/cloudredirect). The original project stopped getting updates in October 2026 and broke with newer Steam builds. This fork keeps it working. All credit for CloudRedirect itself goes to its original author, see [Credits](#credits).

> **Only download CloudRedirect from GitHub:** this fork's [Releases](https://github.com/exadous/cloudredirect/releases) or the original repository. At least one fake website has been spreading malware under this name.

> **Back up your saves.** CloudRedirect hooks deep into Steam and can still break saves. If you only want to get rid of a Steam Cloud error, turn off Steam Cloud for that game instead.

## What it does

CloudRedirect backs up the saves of non-owned AppIDs to your own cloud and keeps them in sync between your devices, the same way Steam Cloud does. Games you own keep using Steam Cloud. It can also sync playtime and achievements.

Where your saves can go:

- OneDrive
- Cloudflare R2
- S3-compatible storage (AWS S3, Backblaze B2, Wasabi, MinIO, ...)
- A local folder or network share
- Google Drive (works, but Google limits it so much that saves may not sync; use one of the others)

## Supported systems

| System | Steam client | Files |
|---|---|---|
| Windows | 64-bit Steam | `CloudRedirect.exe` |
| Linux x86-64 | 64-bit Steam | `CloudRedirect-x86_64.flatpak` (app), or `cloud_redirect.so`, `cloud_redirect_cli` |
| Linux ARM64 (handhelds) | Native arm64 Steam | `CloudRedirect-aarch64.flatpak` (app), or `cloud_redirect-arm64.so`, `cloud_redirect_cli-arm64` |
| NixOS x86-64 / ARM64 | NixOS `programs.steam` | Flake package and NixOS module |

Tested with Steam client `1797911173`. A Steam update can break CloudRedirect until a fix is released here.

## Install

### Windows

1. Download `CloudRedirect.exe` from [Releases](https://github.com/exadous/cloudredirect/releases) and run it.
2. Pick CloudRedirect mode and click **Run All Patches** in Setup.
3. In the Cloud Provider tab, choose where to keep your saves and sign in.
4. Start Steam.

The app and the DLL update themselves from this fork.

### Linux app

1. Download `CloudRedirect-x86_64.flatpak` (or `CloudRedirect-aarch64.flatpak` on ARM) from [Releases](https://github.com/exadous/cloudredirect/releases) and install it:

   ```bash
   flatpak install --user CloudRedirect-x86_64.flatpak
   ```

2. Open CloudRedirect. If you only just installed Flatpak, log out and back in first, or it won't show in the app menu.
3. In Setup, install the bundled library. On ArmadaOS this also adds it to Steam's game mode and desktop start.
4. In the Cloud Provider tab, choose where to keep your saves and sign in.
5. Start Steam.

New versions arrive through Flatpak updates (Discover, GNOME Software or `flatpak update`). After an update, Steam shows a notification when it starts: open CloudRedirect and install the new library in Setup.

Coming from 2.9.0, remove the old app once and install the new file. Your settings stay.

```bash
flatpak uninstall --user org.cloudredirect.CloudRedirect
flatpak install --user CloudRedirect-x86_64.flatpak
```

### Linux without the app

Updates aren't automatic: repeat steps 2 and 3 for each new release.

1. Close Steam.
2. Download the files for your system from [Releases](https://github.com/exadous/cloudredirect/releases): `cloud_redirect.so` and `cloud_redirect_cli` for x86-64, or the `-arm64` versions for ARM.
3. Install them:

   ```bash
   mkdir -p ~/.local/share/CloudRedirect
   cd ~/.local/share/CloudRedirect
   install -m755 ~/Downloads/cloud_redirect.so cloud_redirect.so
   install -m755 ~/Downloads/cloud_redirect_cli cloud_redirect_cli
   ```

   On ARM, use `cloud_redirect-arm64.so` and `cloud_redirect_cli-arm64` as the source files; the installed names stay the same.

4. Set up your storage: `./cloud_redirect_cli setup`
5. Load the library when Steam starts, by adding this to the environment that launches Steam:

   ```
   LD_PRELOAD=/home/<user>/.local/share/CloudRedirect/cloud_redirect.so
   ```

6. Start Steam.

### NixOS (flake)

The flake provides the `x86_64-linux` and `aarch64-linux` packages and a NixOS module. The module loads the library into NixOS's Steam and installs `cloud_redirect_cli` on the system.

Add the flake to your configuration:

```nix
{
  inputs = {
    cloudredirect = {
      url = "github:Exadous/cloudredirect";
      inputs.nixpkgs.follows = "nixpkgs";
    };
    slssteam = {
      url = "github:AceSLS/SLSsteam";
      inputs.nixpkgs.follows = "nixpkgs";
    };
  };

  outputs = inputs@{ nixpkgs, cloudredirect, ... }: {
    nixosConfigurations.my-host = nixpkgs.lib.nixosSystem {
      modules = [
        cloudredirect.nixosModules.default
        ({ pkgs, ... }: {
          programs.steam.enable = true;
          programs.cloudredirect = {
            enable = true;
            # Keep other Steam environment variables, such as SLSsteam's.
            extraEnv.LD_AUDIT = "${inputs.slssteam.packages.${pkgs.stdenv.hostPlatform.system}.sls-steam}/SLSsteam.so";
          };
        })
      ];
    };
  };
}
```

The module also works alongside an existing `programs.steam.package` override such as the one used for SLSsteam: it adds `LD_PRELOAD` while keeping the override's other `extraEnv` settings. If you don't enable the module (or set `nixpkgs.pkgs` manually), add `LD_PRELOAD` yourself inside your `outputs` (where `inputs` is in scope):

```nix
nixosConfigurations.my-host = nixpkgs.lib.nixosSystem {
  modules = [
    ({ pkgs, ... }: {
      programs.steam.package = pkgs.steam.override {
        extraEnv = {
          LD_AUDIT = "${inputs.slssteam.packages.${pkgs.stdenv.hostPlatform.system}.sls-steam}/SLSsteam.so";
          LD_PRELOAD = "${inputs.cloudredirect.packages.${pkgs.stdenv.hostPlatform.system}.default}/cloud_redirect.so";
        };
      };
    })
  ];
};
```

Then run `cloud_redirect_cli setup` in a terminal and restart Steam. If you use SLSsteam, set `DisableCloud: false` in its `config.yaml` as well. Updates arrive by updating the flake input (`nix flake update cloudredirect`) and rebuilding.

### Setup from a terminal (Linux)

`cloud_redirect_cli setup` asks where to keep your saves, signs you in, tests the connection and saves the settings. It works over SSH.

- R2 and S3: have the bucket name and access keys ready (for R2 also the account ID).
- OneDrive and Google Drive: open the link it shows in any browser. If the browser is on another device, it ends on a page that doesn't load; copy that address back into the terminal.

It also asks about playtime and achievement sync. To change only those later, run `cloud_redirect_cli setup stats`. Restart Steam after any change.

### Check that it works

Each release file has a `.sha256` file next to it; `sha256sum <file>` should print the same value. After starting Steam, `~/.config/CloudRedirect/cloud_redirect.log` (Linux) should say `CloudRedirect initialized successfully`.

## Building

Windows (Visual Studio 2022 with C++ and .NET 8, CMake 3.20+):

```bash
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

Linux: use `scripts/build-linux64.sh`, see [LINUX64.md](LINUX64.md). A plain build with your distro's compiler won't load in Steam.

## Credits

- **[Selectively11 / crghofficial](https://github.com/crghofficial/cloudredirect)** made CloudRedirect. This fork only builds on that work.
- Pull requests to the original project, merged here:
  - [Ak4ai](https://github.com/Ak4ai): Steam 1792618285 support, user save rules and the Cloud Status and Save Rules pages ([#2](https://github.com/crghofficial/cloudredirect/pull/2))
  - [The-J-01](https://github.com/The-J-01): Linux x86-64 Steam support ([#6](https://github.com/crghofficial/cloudredirect/pull/6))
  - [frankzzz](https://github.com/frankzzz): AArch64 cloud-enabled slot ([#7](https://github.com/crghofficial/cloudredirect/pull/7))
- Fixes taken from other community forks, with their original commits:
  - [Dankii14](https://github.com/Dankii14/cloudredirect/tree/fix/playtime-valve-case): playtime import fixes and Windows CI
  - [Crapy](https://github.com/Crapy/cloudredirect): Google Drive lookups, unfinished uploads, Linux shutdown and the `steamwebhelper` crash
  - [madoiscool](https://github.com/madoiscool/CloudRedirect): uploads on beta Steam clients and achievement schema updates
  - [MalucoPlayGamer](https://github.com/MalucoPlayGamer/CloudRedirect): deleted files stay deleted
  - [jayool](https://github.com/jayool/cloudredirect): `steamwebhelper` crash

What changed in each version is in the [Releases](https://github.com/exadous/cloudredirect/releases).

## AI disclosure

This fork's own changes are written with AI help (Claude, through Claude Code): code, tests and docs. I decide what changes and test every release in Steam on Windows, Linux and an ARM handheld before publishing it. The work credited above is its authors' own.

## Contributing

Bug reports and pull requests are welcome here. Fixes that also apply to the original project are worth sending there too.

## License

MIT, see [LICENSE](LICENSE).
