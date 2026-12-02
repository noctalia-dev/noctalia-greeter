# Packaging Noctalia Greeter

Notes for distribution packagers. End-user install docs live in the
[README](README.md) and at [docs.noctalia.dev](https://docs.noctalia.dev).

## Package description

Use this short description for package metadata (`pkgdesc`, `Summary`,
AppStream, etc.):

> A minimal login greeter for greetd that matches the look and feel of Noctalia Shell.

## Identity

| | |
|---|---|
| Name | `noctalia-greeter` |
| Homepage | https://github.com/noctalia-dev/noctalia-greeter |
| Docs | https://docs.noctalia.dev |
| License | Project: MIT ([LICENSE](LICENSE)); with bundled Wuffs: `MIT AND (Apache-2.0 OR MIT)` |
| Version | [`VERSION`](VERSION) (shared by Meson and Nix) |
| Session wrapper | `noctalia-greeter-session` (what greetd should run) |

## Build

- Build system: [Meson](https://mesonbuild.com/) >= 1.1 + Ninja. The repo [`Justfile`](Justfile) is convenience only.
- Language: C++23 (greeter client), C (wlroots compositor).
- Recommended for packages: `meson setup build --buildtype=plain`.
- **wlroots 0.20** and **wayland-server** are required (the compositor is not optional).

Run the upstream test suite as part of the package build:

```sh
meson test -C build --print-errorlogs
```

Build environments need Meson, Ninja, a C/C++ compiler, and pkg-config.
Git is optional; when available in a checkout it supplies build revision metadata. Map these requirements to
the target distribution's package names and build dependency conventions.

Install with the prefix you intend to ship. Greetd `command` must point at the installed `noctalia-greeter-session` path (often `/usr/bin/...`, not `/usr/local/bin/...`).

### Versions and shared libraries

Bump the single line in [`VERSION`](VERSION) before tagging `v<VERSION>`.
Meson, Nix, `--version`/`-v`, and startup logs read that release version.
Git checkouts additionally report `git describe --tags --always --dirty=-dirty
--abbrev=12`; Meson refreshes this during builds. Source archives and builds
without Git omit the revision from the display label. The release verifier
checks the tag against `VERSION` from the signed commit. Older tags with a literal
Meson project version remain supported.

Pushing a matching `v<VERSION>` tag runs the GitHub Release workflow, following
Noctalia's release process. It verifies the maintainer's OpenPGP tag signature,
then creates a GitHub release with generated notes. Source archives are the
standard downloads provided by GitHub; the workflow uploads no custom archives
or binaries. Rerunning the workflow preserves an existing release. Stable Arch
packages are maintained in Extra; the `-git` AUR package tracks development
snapshots independently. Existing tags are not automatically backfilled with
releases.

The Noctalia UI core (`lib/`) and desktop-widget library (`desktop-widgets/`)
are local source mirrors. Builds never fetch either library or require a sibling
checkout. Generic changes belong in Noctalia first; then resync the corresponding
subtree unmodified and run the greeter suite. Mirroring can use Noctalia's current
working tree; an upstream commit is not a prerequisite.

With Git and rsync installed, use `just sync-lib` or `just sync-desktopwidgets`
to mirror from the sibling `../noctalia` checkout. For another location, run
`tools/sync-lib.sh /path/to/noctalia` or
`tools/sync-desktopwidgets.sh /path/to/noctalia`. Both helpers refuse to overwrite
uncommitted changes in their destination subtree. The UI sync includes
`third_party/` because the greeter uses its codec pack.

Copy Noctalia's root LICENSE into each mirror and preserve library assets and
third-party notices. Include both subtrees in source archives and Nix inputs.
The widget library consumes the greeter's existing `noctalia_ui_dep`, so there is
one UI core per binary and no separately installed widget shared library.
Greeter adapters, configuration validation and providers stay outside the mirrors.

### Installed layout

```text
<prefix>/bin/noctalia-greeter
<prefix>/bin/noctalia-greeter-compositor
<prefix>/bin/noctalia-greeter-session
<prefix>/bin/noctalia-greeter-xsession
<prefix>/bin/noctalia-greeter-apply-appearance
<prefix>/bin/noctalia-greeter-prepare
<prefix>/bin/noctalia-greeter-print-greetd-config   # optional helper
<prefix>/share/noctalia-greeter/assets/...
<prefix>/share/noctalia-greeter/setup_greeter_system.sh
<prefix>/share/polkit-1/actions/org.noctalia.greeter.apply-appearance.policy   # optional; see Polkit
<prefix>/lib/tmpfiles.d/noctalia-greeter.conf       # optional; see below
```

The default UI supports full and configured-defaults compact cards. Administrator component settings live under `[layout]` in `greeter.toml`; existing appearance sync does not export or overwrite them. No running Noctalia shell or editor is required for the UI. See [component configuration](docs/user/configuration.md#component-layout).

The shipped `assets/` tree is **required at runtime**. Copying only `noctalia-greeter` breaks fonts, icons, and UI resources.

The conventional-distribution `passwordless-sync` policy manager is part of
the main `noctalia-greeter` binary; it does not add another installed
executable. It is usable only when the apply helper and Polkit action are also
installed in their configured prefix paths.

Install the policy in the action directory that polkitd actually loads,
normally `/usr/share/polkit-1/actions`. The standard distribution prefix
`--prefix=/usr` gives that layout. A policy under `/usr/local/share` is not
normally discovered merely because the greeter was built with that prefix.

Runtime override: `NOCTALIA_GREETER_ASSETS_DIR` points at an alternate assets tree.
Shared glyph fonts come from its `library/` subtree, falling back to the shipped
library assets when only application artwork is overridden.
`NOCTALIA_GREETER_LIBRARY_ASSETS_DIR` can override those fonts separately.

## Dependencies

No Qt or GTK. UI is Wayland + OpenGL ES (EGL/GLES, or `libepoxy` when separate
EGL/GLES pkg-config modules are missing).

### Build-time (required)

Canonical list is the `dependency(...)` / header checks in
[`meson.build`](meson.build). The [source-build guide](docs/user/building-from-source.md)
has dependency installation commands for several distributions.

Notes packagers hit often:

- **wlroots 0.20** (`wlroots-0.20` pkg-config) and **wayland-server** are
  required. The compositor is not optional.
- **libinput** is a direct compositor dependency and needs headers and
  pkg-config metadata at build time, plus the library at runtime.
- **stb** must provide `stb/stb_image_resize2.h` (older `stb_image_resize`
  only packages are not enough).
- **libxml2** headers and pkg-config metadata are required to build the
  installed-policy validator used by `passwordless-sync enable`.
- **libwebp** is required by the current Meson build for WebP wallpaper decoding.
- **libjxl** is required for JPEG XL wallpaper decoding. It must provide both
  the `libjxl` and `libjxl_threads` pkg-config modules.
- **tomlplusplus** is required to parse the greeter config file.
- **nlohmann_json** is required to parse json for IPC.

### Vendored (no system package)

The shared UI and widget libraries live under `lib/` and `desktop-widgets/`
(MIT; see their LICENSE files). Wuffs image
decoding is bundled under `lib/third_party/wuffs/` (`Apache-2.0 OR MIT`), including
both license texts. Packages should preserve these notices alongside the
project's [LICENSE](LICENSE). The required assets include
`library/fonts/tabler-icons-license.txt`; preserve it when packaging the asset
tree.

### Runtime

| Dependency | Role |
|---|---|
| **greetd** | Display manager; greeter runs as greetd's `default_session` |
| **D-Bus** | `noctalia-greeter-session` wraps the compositor in `dbus-run-session` |
| Bash | Installed setup scripts |
| C++ runtime libraries | Greeter and helper binaries |
| PAM (`/etc/pam.d/greetd`) | Authentication |
| Wayland sessions | `.desktop` files under `wayland-sessions` (niri, Hyprland, etc.) |
| X11 sessions (optional) | `.desktop` files under `xsessions`, run through `noctalia-greeter-xsession` |
| `xinit` (optional) | Provides `startx`, required at runtime for `xsessions` entries to actually start (not needed for wayland-sessions) |
| wlroots 0.20 | `noctalia-greeter-compositor` (KMS, libinput, xkbcommon, wayland-server) |
| libinput | Direct input handling in the compositor |
| Mesa / EGL / GLES | Greeter client rendering (or epoxy where distros split packages that way) |
| Cairo, Pango, Fontconfig, FreeType, HarfBuzz, librsvg, GLib | Text and UI rendering |
| libxml2 | Validate the installed Polkit action before enabling passwordless sync |
| libwebp | WebP wallpaper decoding |
| libjxl | JPEG XL wallpaper decoding |

Optional:

| Dependency | Role |
|---|---|
| **Polkit daemon and `pkexec`** | Authorize `noctalia-greeter-apply-appearance --sync`; some distributions package `pkexec` separately |

Optional pairing with **[Noctalia v5](https://github.com/noctalia-dev/noctalia)**
for wallpaper/palette sync from shell settings. The constrained sync protocol
requires Greeter 1.4.0 or newer together with the next Noctalia release after
5.0.1; current `-git` packages, `main` checkouts, or manual builds from current
`main` work when both projects are up to date. Older and mixed-version
combinations retain the administrator-authenticated legacy protocol. Noctalia
requires the installed helper and its directory chain to be root-owned and not
group- or world-writable before either protocol is elevated.

## greetd integration

greetd should run the **session wrapper**, not the greeter binary directly:

```toml
[default_session]
command = "/usr/bin/noctalia-greeter-session"
user = "greeter"
```

Use the real path from your package prefix.

The compositor admits toplevels only from its launched greeter PID. Package
launchers around the greeter binary must `exec` the final executable, preserving
that PID. The session wrapper uses `/tmp/noctalia-runtime-<uid>`, requires a real
directory owned by that UID, and enforces mode `0700`; it refuses a symlink or
foreign-owned path before starting the compositor.

Optional pinned session:

```toml
command = "/usr/bin/noctalia-greeter-session -- --session niri"
```

`setup_greeter_system.sh` (installed under `share/noctalia-greeter/`) prepares
state, prints a ready-to-paste block, and directly patches greetd PAM for a
systemd/elogind runtime module. Use it only when that PAM change is appropriate
for the target distribution. A package that needs only state initialization
can invoke `noctalia-greeter-apply-appearance --setup-system` instead.

Integrate greetd configuration, PAM, and service management according to the
target distribution's conventions. Reuse its existing PAM stack when it
already supplies the required session setup. Document any manual state
initialization steps in the [installation guide](docs/user/installation.md#initialize-greeter-state).

Do **not** put environment assignments inside greetd TOML (`FOO=1 /path/...` is invalid). Use a plain path, or `env FOO=1 /path/...` in `command` if needed.

### Generate a deployment profile

An opt-in build target generates packaging artifacts under
`build/data/deployment/`: a greetd config, account/state declarations, an exec
launcher and systemd/OpenRC/runit/dinit service templates. It does not install
services. The installed `noctalia-greeter-prepare` validates the selected config,
account/primary group, VT, PAM policy files, binaries and assets before creating
missing state. It preserves existing files and declarative symlinks, reports
ownership conflicts, and never creates accounts or edits PAM. Both PAM roles
must be explicit in the managed config; the command must directly select the
installed session wrapper. The legacy `--setup-system` entrypoint uses the same
ensure-only state initialization without deployment preflight.
The OpenRC artifact is `noctalia-greeter`; `noctalia-greeter.run` is the runit
service directory's `run` script.

```sh
meson configure build -Ddeployment_profile=true \
  -Ddeployment_user=ACCOUNT -Ddeployment_group=PRIMARY_GROUP
meson compile -C build deployment-profile
```

Use the intended account's actual primary group. Accounts are reused by default;
set `deployment_create_account=true` only when your package owns provisioning.
Meson installation directories determine paths; override `deployment_greetd`,
`deployment_config`, `deployment_state_dir`, `deployment_vt` and the two
`deployment_*pam_service` options to match your package. `deployment_openrc_run`
selects the OpenRC interpreter; `deployment_openrc_dependencies` and
`deployment_dinit_dependencies` select native prerequisites. The optional
tmpfiles fragment uses creation-only mode/ownership markers and requires an
implementation supporting that syntax.

For deployment preflight, run the generated launcher's preparation command as
root, with the intended `NOCTALIA_GREETER_STATE_DIR`. PAM lookup checks the build's
sysconfdir, `/etc/pam.d` and `/usr/lib/pam.d`; repeated `--pam-dir PATH` options
replace that search list for other policy locations. Preflight checks policy
presence, not authentication or session registration. These templates are build
artifacts and are not installed as native services.

## Greeter session user resolution

Several tools need the Unix account greetd uses for the greeter session
(`noctalia-greeter-apply-appearance`, `setup_greeter_system.sh`, appearance sync
chown). Resolution is implemented in [`src/greeter/greetd_user.cpp`](src/greeter/greetd_user.cpp)
and exposed as `noctalia-greeter-apply-appearance --print-greeter-user`.

### Precedence

| Order | Source | When it applies |
|---|---|---|
| 1 | `GREETER_USER` | Explicit override (packagers, custom layouts) |
| 2 | Owner of the state dir | Dir exists and is owned by a non-root uid |
| 3 | Greetd config | `GREETD_CONFIG`, then `/etc/greetd/config.toml` |
| 4 | Fallback | First existing account named `greeter`, then `greetd` |

State dir path: `/var/lib/noctalia-greeter` by default, or `NOCTALIA_GREETER_STATE_DIR`.

Greetd config parsing looks for a session block whose `command` contains
`noctalia-greeter`, then falls back to `[default_session].user`. This is a
small hand parser, not full TOML.

### What packagers should do

Create the state dir with mode `0750` and ownership matching the account
greetd uses for the greeter session. Use the distribution's tmpfiles hook or
an appropriate installation script. Once ownership is correct, step 2 wins
and tools do not need to read greetd config at all. This covers distros where
greetd's live config is not `/etc/greetd/config.toml`.

```sh
# Example postinst fragment (adjust user and paths)
greeter_user=greeter
greeter_group=$(id -gn "${greeter_user}")
state_dir=/var/lib/noctalia-greeter
install -d -m 0750 -o "${greeter_user}" -g "${greeter_group}" "${state_dir}"
```

To initialize `greeter.toml` and `sync.toml` or migrate legacy state, use the
installed helper as root. Pass the intended account explicitly when changing
users, because an existing state-directory owner takes precedence over greetd
configuration:

```sh
GREETER_USER=greeter /usr/bin/noctalia-greeter-apply-appearance --setup-system
```

**First install / greenfield:** ownership cannot work until the directory exists
and is chowned. Bootstrap uses greetd config (step 3) or `GREETER_USER`. We do
not try to discover greetd's config path from systemd units or other heuristics;
that is fragile and still misses custom layouts.

| Situation | Approach |
|---|---|
| Normal packaged install | Use distro tmpfiles hooks or create state with the correct owner in an installation script |
| Nonstandard greetd config location | Set `GREETER_USER` for setup/sync tools, or `GREETD_CONFIG` if the file path is known |
| Manual state initialization | Run `noctalia-greeter-apply-appearance --setup-system` after configuring the account and ownership |
| NixOS | [`nix/nixos-module.nix`](nix/nixos-module.nix) wires user, tmpfiles, and greetd `command` |

### tmpfiles.d

Meson installs `lib/tmpfiles.d/noctalia-greeter.conf`, which creates
`/var/lib/noctalia-greeter` with mode `0750` as `greeter:greeter`. Distributions
with tmpfiles integration can apply it during installation and at boot.
It **hardcodes** the `greeter` user and does not initialize configuration files.

If your package uses a different session user, adapt or omit the packaged
rule. Administrators can override it with
`/etc/tmpfiles.d/noctalia-greeter.conf`:

```text
d /var/lib/noctalia-greeter 0750 ACCOUNT GROUP -
```

Use the actual account and primary group, then run
`systemd-tmpfiles --create noctalia-greeter.conf`. A one-time `chown` or helper
invocation alone does not fix an incompatible rule: it would reset ownership
at the next boot. On systems without tmpfiles processing, the state helper or
an installation script must create the directory instead.

## System paths

| Path | Owner | Purpose |
|---|---|---|
| `/var/lib/noctalia-greeter/` | greetd session user (`0750`) | `greeter.toml`, `sync.toml`, wallpapers, synced layout |
| `/etc/greetd/config.toml` | root (readable by greeter user) | greetd session definition (bootstrap only for user resolution) |
| `/etc/pam.d/greetd` | root | Distribution-managed PAM stack; full setup script can add an elogind/systemd runtime module |

Override the runtime/setup state dir with `NOCTALIA_GREETER_STATE_DIR` (it must
match across greetd, setup scripts, and legacy helper modes). The constrained
`--sync` operation deliberately ignores this environment variable and supports
only `/var/lib/noctalia-greeter`; packagers using another state path must keep
sync administrator-authenticated. Use an absolute custom path and explicitly
forward the variable through the privilege boundary when invoking the legacy
helper.

Logging under greetd defaults to **syslog** (journald / system logger). The
session wrapper parks stdout/stderr; use `NOCTALIA_GREETER_LOG=stderr` or a file
path for debugging.

## Polkit (optional)

Only needed for **Noctalia Shell appearance sync**. Login and local `greeter.toml`
config work without polkit.

With Greeter 1.4.0 or newer and the next Noctalia release after 5.0.1, Shell
sync runs:

```text
pkexec noctalia-greeter-apply-appearance --sync <staging-dir>
```

Current `-git` packages, `main` checkouts, or manual builds from current `main`
use the same protocol when both projects are up to date. Older and
mixed-version combinations use the permanently supported legacy positional
call:

```text
noctalia-greeter-apply-appearance <staging-dir>
```

That legacy call must remain administrator-authenticated and may be launched
through `run0`, `pkexec`, or Noctalia's configured privilege-command prefix. It
must never be covered by a passwordless rule.

The constrained staging directory is exactly
`/run/user/$PKEXEC_UID/noctalia-greeter-sync`, on the caller's protected runtime
filesystem. A logind/elogind-style `/run/user/<uid>` runtime directory is
therefore required for this mode.

Policy ships as `org.noctalia.greeter.sync-appearance` (admin auth by default)
and matches only the helper's `--sync` mode. The constrained mode validates
caller-owned staging files, drops to `/var/lib/noctalia-greeter`'s greeter
owner, and applies appearance without accepting session commands. When the
legacy helper is launched through `pkexec`, it receives Polkit's generic
administrator authorization.

Passwordless authorization is an explicit system-administrator choice. Do not ship
a blanket `YES` rule or enable passwordless sync by default. The packaged policy
must keep administrator authentication as its default; this is a supported
long-term workflow, and omitting a site-local allow rule must produce an
administrator prompt on every constrained sync.

Conventional packages should expose the installed CLI used to manage the
site-local rule:

```text
sudo noctalia-greeter passwordless-sync enable USER
noctalia-greeter passwordless-sync status [USER]
sudo noctalia-greeter passwordless-sync disable USER
```

Do not invoke `enable` from a package installation or upgrade script. The
administrator must choose each allowed login account explicitly. The command
must manage only its own rule under `/etc/polkit-1/rules.d`, preserve other
administrator-authored policy, remove a user's managed authorization when it is
disabled, and leave no stale allow rule after every managed user is disabled.
Packages still need to ship the action XML and apply helper shown in the install
layout above.

Declarative integrations can generate the equivalent policy instead. The
project NixOS module exposes `passwordless-sync-users` and enables
Polkit/`pkexec` even when that list is empty. The
[user sync guide](docs/user/sync.md#conventional-packaged-distributions)
documents the conventional CLI, NixOS configuration, manual rule, and runtime
requirements without treating any one packaging model as universal.

Older packages do not provide the `org.noctalia.greeter.sync-appearance`
action, so the new rule cannot authorize them. Never adapt it to the old
`org.noctalia.greeter.apply-appearance` action: releases through 1.3.1 scope
that action only by executable path and it also covers the positional helper.

## What Noctalia Greeter is not

- Not a replacement for greetd itself.
- Not tied to a single distro's greetd config layout beyond the precedence table above.

## Contact

- Issues: https://github.com/noctalia-dev/noctalia-greeter/issues
- Discord: https://discord.noctalia.dev
