# CloudRedirect

""Steam Cloud"" for 'lua' games.

> **This is a community-maintained fork of [crghofficial/cloudredirect](https://github.com/crghofficial/cloudredirect).** The original project has had no commits since October 2026, its open pull requests went unanswered for weeks, and the last release stopped working on current Steam builds. This fork collects those pull requests plus new fixes so CloudRedirect works again. See [What this fork changes](#what-this-fork-changes).
>
> **The changes made in this fork are written with AI assistance.** See [AI disclosure](#ai-disclosure).
>
> The upstream author's warning still applies: **only download CloudRedirect from GitHub (this fork's [Releases](https://github.com/exadous/cloudredirect/releases) or the original repository). Other websites are not operated or endorsed by either project, and at least one fake site was distributing malware.**

> ****This software is experimental and under active development.**** The underlying techniques are fairly insane. What this software tries to do is nuts to attempt. This software could damage your save files and probably will! It could overwrite your saves, cause weird conflicts, make your saves disappear, make you cry. Back up any saves you care about before using this software.

But it probably won't. It's been very solid for a long time.

>****Do not use this if you do not actively want cloud saves for "lua" games. If all you care about is the Steam Cloud error, disable Steam Cloud in properties for that game.****

## What this fork changes

Based on upstream `master` (v2.6.6 sources, last release v2.6.5). First fork release: **v2.6.7**; fixes from other community forks: **v2.6.8**; playtime sync between PCs and Linux release files: **v2.7.0**; Linux ARM64 support: **v2.8.0**.

### AI disclosure

The changes made in this fork are written with AI assistance: Anthropic's Claude, through Claude Code. That covers the code, the tests, the analysis of new Steam builds, the documentation and the release notes. The maintainer decides what gets changed, and each change is tested in Steam on real hardware (Windows, Linux x86-64 and an ARM64 handheld) before it is released.

This applies to everything listed under "New in this fork", "Playtime between PCs" and later releases. The merged upstream pull requests and the fixes ported from other community forks are their authors' work (credited in the sections below); only adapting them to this fork was done with AI assistance.

### Merged upstream pull requests

- [#2](https://github.com/crghofficial/cloudredirect/pull/2) – Steam build 1792618285 support (engine offset derived at runtime, upload RPCs at vtable slot 4), user-added Auto-Cloud rules from `added-rules.json`, and the Cloud Status and Save Rules pages in the Windows app.
- [#6](https://github.com/crghofficial/cloudredirect/pull/6) – Linux x86-64 Steam client support: SteamRT64 hooks, hardened startup/shutdown and hook rollback, Headcrab launcher integration, CLI install repair, ABI checks, Flatpak packaging and a CI build matrix. (Same code as The-J-01's `fix/linux-steamrt64` branch.)
- [#7](https://github.com/crghofficial/cloudredirect/pull/7) – AArch64: resolve the `CUserRemoteStorage` cloud-enabled slot.

### New in this fork

- **Windows: Steam build 1794536281 support.** That Steam update broke CloudRedirect (crash on start, saves not redirected). The runtime resolver now copes with the new layout instead of relying on hardcoded offsets:
  - `GetAppInfo` is found through its callers next to `GetSection`, since its first instruction changed.
  - The `CProtoBufMsgBase` layout (it grew by 8 bytes) is detected at runtime, with a fallback that finds the message constructor/destructor when the old signatures no longer match. Message body, header, EMsg and connection offsets are derived from it, fixing a crash in the send hook.
  - The logged-in user is found by calibrating the `CSteamEngine` user map at runtime (it moved from `0xCE0` to `0x10C8`), with memory checks before every read.
  - The playtime sync wrapper is validated before it is written.
- **Linux: Flatpak update check** no longer treats build metadata (`+...`) as part of the version, so the app stops offering updates it already has ([#3](https://github.com/crghofficial/cloudredirect/issues/3)).
- **All providers: quota backoff.** When a provider rejects requests for quota/rate limits, every sync worker now pauses together (1 s, doubling up to 30 s while rejections continue) instead of each worker retrying on its own and making it worse. The provider's rejection reason is written to the log.
- **Failed uploads no longer roll saves back (v2.6.8).** When a save could not be uploaded (provider offline, quota, full disk), CloudRedirect used to leave the cloud on the older save. Steam still considered the new save synced, so on the next launch it downloaded the older cloud save over the newer one. Now the save is kept locally, recorded in `unpushed_batch.cloudredirect` next to the game's local cloud cache, and uploaded in the background until it reaches the cloud, also after a Steam restart. Until then, Steam is never handed the older cloud copy, and the next save the game makes uploads both.
- **Retired achievement schema fetch removed (v2.7.0).** Upstream turned it off in August 2026; its leftover code is gone, so the log no longer reports `GetUserStatsVtable FAILED` on Steam 1794536281.
- **Updates come from this fork.** The Windows app's updater, the DLL's auto-update and the Releases links point to `exadous/cloudredirect`.
- **Linux release files (v2.7.0).** Each release also carries the x86-64 Linux library and CLI. See [Updating on Linux](#updating-on-linux).
- **Linux ARM64 (v2.8.0).** Runs in Valve's native arm64 Steam client (`steamrtarm64`), as used on ARM handhelds, with saves, playtime and live playtime updates working as on x86-64. Releases carry `cloud_redirect-arm64.so` and `cloud_redirect_cli-arm64`. See [Linux ARM64](#linux-arm64).
- **Linux: Proton detection (v2.8.0).** A game set to Proton through Steam's compatibility tool setting (Properties > Compatibility, or set by the distribution for every game) was taken for the native Linux version, so CloudRedirect looked for its saves in the Linux folders. It now follows the same setting as Steam.
- **Linux: notification name (v2.8.0).** Notifications show "CloudRedirect" as the sender instead of "notify-send".

### Playtime between PCs (v2.7.0)

Playtime and the "last played" date now follow you between PCs, on Windows and on Linux (x86-64 Steam).

- **Linux tracks playtime.** The x86-64 Linux client now records play sessions, so time played on Linux is added to the total and uploaded.
- **Correct right after Steam starts.** Steam's library shows the combined playtime and the latest "last played" date from all PCs as soon as it has logged in, including when the cloud provider is slow to answer.
- **Last played follows you.** If you played more recently on another PC, the library shows that date instead of the last time you played on this one.
- **Live updates.** While Steam is open, playtime and "last played" from another PC appear about a minute after that PC uploads, without restarting Steam. This also works when CloudRedirect is loaded by another tool.

### Ported from other community forks (v2.6.8)

Each fix was checked against this fork first and only taken if the bug was present here. Commits keep their original authors.

- **Playtime** ([Dankii14](https://github.com/Dankii14/cloudredirect/tree/fix/playtime-valve-case)):
  - Playtime is imported even when Steam writes `"valve"` in lowercase in `localconfig.vdf`. Includes a regression test.
  - Imported playtime is uploaded, so other PCs receive it.
  - Playtime is reconciled after the cloud pull, not before.
- **Google Drive** ([Crapy](https://github.com/Crapy/cloudredirect)): a failed lookup (rate limit, server error) is no longer treated as "missing", so it no longer creates duplicate folders, second copies of files or needless re-uploads. Includes a test. This replaces our own quota backoff with Crapy's, which treats a burst of rejections as one event.
- **Unfinished uploads** ([Crapy](https://github.com/Crapy/cloudredirect)): an upload cut off by Steam exiting is finished the next time Steam checks that game's cloud files. Crapy's fork also reports a failed upload to Steam as a failure; testing showed Steam still marks the save as synced and never retries, so this fork handles failed uploads its own way (see "Failed uploads no longer roll saves back" below).
- **Upload requests on beta Steam clients** ([madoiscool](https://github.com/madoiscool/CloudRedirect)): messages are no longer cut short when the Steam version can't be detected, which dropped the filename from uploads.
- **Achievements** ([madoiscool](https://github.com/madoiscool/CloudRedirect)): a newer achievement schema fetched by Steam is adopted instead of being overwritten with the cached one.
- **Lua sync** ([MalucoPlayGamer](https://github.com/MalucoPlayGamer/CloudRedirect)): a lua you delete stays deleted instead of coming back from the cloud. Lua sync is off by default.
- **Linux shutdown** ([Crapy](https://github.com/Crapy/cloudredirect)): provider retries stop when Steam exits, so a rate-limit backoff doesn't hold up Steam's exit. Windows keeps waiting, so the last save upload can finish.
- **Linux `steamwebhelper` crash** ([Crapy](https://github.com/Crapy/cloudredirect), also [jayool](https://github.com/jayool/cloudredirect)): `LD_PRELOAD` is removed from the contained Steam client as soon as the library loads, before Steam starts its web helpers. Not yet tested on Linux in this fork.
- **Windows CI** ([Dankii14](https://github.com/Dankii14/cloudredirect/tree/fix/playtime-valve-case)): builds the DLL and CLI and runs the tests on every push.

### Known issues

- **Google Drive is unreliable.** CloudRedirect signs in to Google Drive with a shared public OAuth client that belongs to someone else. Google now limits that client to very few requests per minute per user, so uploads fail with `Quota exceeded … Units per minute per user` and saves may not sync. Steam can also sit on "checking cloud status" when launching a game, and take a minute or more to exit. The backoff above reduces the errors but cannot remove the limit. **Use OneDrive, Cloudflare R2, an S3-compatible bucket or a local/mapped folder instead.**
- **Linux doesn't update automatically from this fork.** The Flatpak repository and the Headcrab installer still download the original project's builds. Install this fork's Linux files by hand, see [Updating on Linux](#updating-on-linux).
- **Linux ARM64** has been tested on one handheld with the arm64 Steam client 1792618285. A different Steam client build may not be recognized; CloudRedirect then shows "Incompatible Steam client - hooks disabled" and Steam runs without it.
- **Linux:** before v2.6.8, `steamwebhelper` could crash and games wouldn't launch while the library was preloaded. v2.6.8 includes a fix, and the fork has run without the crash on CachyOS (x86-64 Steam with SLSsteam) since. If it still happens, set the game's launch options to `env -u LD_PRELOAD %command%`.

## What it does

First, some back story:

Once upon a time, there was a tool called SteamTools. SteamTools supported cloud saving, kind of.

Later, Valve patched the (sinful) thing SteamTools did to sync saves. Specifically, SteamTools rewrote requests to AppID 760, which is Steam Screenshots. It sent all Steam Cloud requests for non-owned AppIDs there. It did not create prefixes for each individual game, which means that each lua app shared the saves with all others. This can cause saves to conflict if multiple games use the same save file name. This also means that your saves are replicated in the `Steam/Userdata/<steamid>/<appid for lua game>` folder for each lua app.

It also did not support Steam AutoCloud games at all. It would simply show a fake success message for those games.

What _this_ tool does is redirect Steam Cloud requests for games that are injected to Google Drive/OneDrive/a local folder, including AutoCloud games. Everything is native inside the Steam Client, but the actual data is read/written to and from your cloud account. This was much harder to do than just redirecting read/write to an AppID that your account owns, but it was fun to make. It also is less likely to piss off Valve.

## How it works

CloudRedirect for Windows consists of a C++ DLL and a WPF companion app:

1. The companion app is used to copy the DLL to your Steam folder and let the user login to their cloud provider.
2. The DLL hooks Steam's internal cloud save RPC handlers via ~~vtable interception~~ black magic.
3. When a lua game attempts to read or write cloud save data, the DLL intercepts the calls and redirects it. If the game is owned, the game uses normal Steam Cloud as expected. If a lua is present that only unlocks DLC, the game will use normal Steam Cloud.
4. More dark magic occurs. Saves sync. Bytes flow. This all is visible in the Steam UI and looks identical to normal Steam Cloud functionality.

Same rough idea on Linux, but involving a flatpak application and a library that is loaded on steam startup instead. 
   
## Supported cloud providers

- **Google Drive**
- **OneDrive**
- **Cloudflare R2**
- **S3-Compatible** - AWS S3, MinIO, Backblaze B2, Wasabi, DigitalOcean Spaces, and any self-hosted S3 server.
- **Local folder / mapped drive** - by request of literally one user.

With more to come over time. 

## Usage (Windows)

Grab the latest release from the [Releases page](https://github.com/exadous/cloudredirect/releases).

Run the EXE. Pick your mode - STfixer mode for fixes to ST bugs, CloudRedirect mode for the good stuff. In Setup, hit 'Run All Patches'. Go to the Cloud Provider tab, select your provider. If it is a cloud provider, sign in to it.

That's it. Go launch Steam and watch the magic.

## Usage (Linux)

Edit your SLSsteam config, set DisableCloud to No. 


```curl -fsSL headcrab.pages.dev | bash```

Open the CloudRedirect app, sign into a provider.

Edit your SLS config. The games you want to sync must be specified under AdditionalApps in your SLS config. This requirement will go away in the future. 

Now launch Steam and watch your games sync!

### Updating on Linux

The installers above still give you the original project's library. To use this fork's, replace it by hand after setting CloudRedirect up once. Each [release](https://github.com/exadous/cloudredirect/releases) has `cloud_redirect.so` and `cloud_redirect_cli` for the x86-64 Steam client, with a `.sha256` file for each.

1. Close Steam.
2. Download `cloud_redirect.so`, `cloud_redirect_cli` and their `.sha256` files.
3. Check each download: the output of `sha256sum cloud_redirect.so` must start with the text in `cloud_redirect.so.sha256` (same for the CLI).
4. Replace the installed files, keeping a backup:

   ```bash
   cd ~/.local/share/CloudRedirect
   cp cloud_redirect.so cloud_redirect.so.bak
   install -m755 ~/Downloads/cloud_redirect.so ~/Downloads/cloud_redirect_cli .
   ```

5. Start Steam.

Afterwards the Flatpak app's Setup page says "The bundled build differs from the installed build" and offers an update. Don't install it: it puts the original project's library back. To undo, copy `cloud_redirect.so.bak` back over `cloud_redirect.so`.

### Linux ARM64

For devices running Valve's native arm64 Steam client (`steamrtarm64`) with SLSsteam, such as ARM handhelds. Use `cloud_redirect-arm64.so` and `cloud_redirect_cli-arm64` from the [release](https://github.com/exadous/cloudredirect/releases); the x86-64 files can't load in this client.

There is no CloudRedirect app for arm64. The command-line tool sets up the cloud provider instead, and works over SSH.

1. Close Steam.
2. Download `cloud_redirect-arm64.so`, `cloud_redirect_cli-arm64` and their `.sha256` files, and check them as above.
3. Install them under the usual names:

   ```bash
   mkdir -p ~/.local/share/CloudRedirect
   cd ~/.local/share/CloudRedirect
   install -m755 ~/Downloads/cloud_redirect-arm64.so cloud_redirect.so
   install -m755 ~/Downloads/cloud_redirect_cli-arm64 cloud_redirect_cli
   ```

4. Choose a cloud provider and sign in (see [Setup from a terminal](#setup-from-a-terminal-linux)):

   ```bash
   ./cloud_redirect_cli setup
   ```

5. Load the library in the environment that starts the Steam client, next to SLSsteam's `LD_AUDIT` line (for example the Steam client env file your distribution uses):

   ```
   LD_PRELOAD=/home/<user>/.local/share/CloudRedirect/cloud_redirect.so
   ```

6. In SLSsteam's `config.yaml`, set `DisableCloud: no`.
7. Start Steam. `~/.config/CloudRedirect/cloud_redirect.log` should say `CloudRedirect initialized successfully`.

To undo, remove the `LD_PRELOAD` line and set `DisableCloud` back.

### Setup from a terminal (Linux)

`cloud_redirect_cli setup` asks which provider to use, tests it and saves the settings in `~/.config/CloudRedirect/`. It needs no desktop, so it works over SSH. `cloud_redirect.so` has to be in the same folder under that exact name.

- **R2 and S3-compatible storage:** have the bucket name, access key ID and secret access key ready. For R2, also the account ID.
- **Folder:** a folder on the device or a mounted network share.
- **OneDrive and Google Drive:** setup prints a sign-in link. Open it in a browser on any device. If that isn't the device you are setting up, the browser ends on a page that doesn't load: copy its address and paste it into the terminal.

It then asks whether to sync playtime and achievements too. Both are off unless you turn them on.

Restart Steam afterwards. Run setup again to change the provider, or `cloud_redirect_cli setup stats` to change only the playtime and achievement options.

## Building from source (Windows)

### Prerequisites

- Visual Studio 2022 (or Build Tools) with the C++ and .NET 8 workloads
- CMake 3.20+

### Build

```bash
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

This builds both the C++ DLL (`build/Release/cloud_redirect.dll`) and publishes the WPF app (`ui/bin/publish/CloudRedirect.exe`). The DLL is automatically embedded into the executable.

Or don't build it? Building Windows apps is pain.

## Building from source (Linux)

For current x86-64 Steam clients, run `scripts/build-linux64.sh` on any distro; see [Linux x86-64 build and validation](LINUX64.md). A plain `cmake` build with your distro's compiler is refused, because Steam may not load it or may not start. The `LINUX_32BIT` instructions below target legacy i386 clients.


Oooooh boy. Yeah. Have fun. 

You need to build against glibc 2.31 or older. Ubuntu 20.04 would work, if you dislike yourself. There's also an ancient version of Fedora that fits the bill. Or Debian 11. Distrobox is the way, here. Don't even bother trying to build under whatever distro you daily, you'll wind up fighting it for no reason. Distrobox exists for a reason. 

If you are building under Ubuntu 20.04, GCC 12 is needed along with the 32-bit multilib stuff. System cmake is ancient garbage, you'll have to update it.

Then specify -DLINUX_32BIT=ON and wham bam.

Isn't building for weird distros _fun?_

## Contibuting

CloudRedirect is open source. I welcome PRs. I love PRs.

I don't _love_ downstream forks. You have a right to fork and do what you want, but if you make something useful, if you fix issues...I'd much prefer they be sent upstream! Help me help you! If you identify a problem/add a provider/improve the tool in any way, please consider submitting your changes as a PR, rather than keeping them in a downstream fork.
