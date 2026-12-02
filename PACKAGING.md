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
| **D-Bus and `dbus-run-session`** | The session wrapper uses `dbus-run-session`; some distributions split it into a separate package |
| IANA timezone data (`tzdata`) | Named clock timezones |
| Bash | Installed setup scripts |
| C++ runtime libraries | Greeter and helper binaries |
| PAM (`/etc/pam.d/greetd`) | Authentication |
| Wayland sessions | `.desktop` files under `wayland-sessions` (niri, Hyprland, etc.) |
| X11 sessions (optional) | `.desktop` files under `xsessions`, run through `noctalia-greeter-xsession` |
| `xinit` (optional) | Provides `startx`, required at runtime for `xsessions` entries to actually start (not needed for wayland-sessions) |
| wlroots 0.20 | `noctalia-greeter-compositor` (KMS, libinput, xkbcommon, wayland-server) |
| libinput | Direct input handling in the compositor |
| Mesa / EGL / GLES | Greeter client rendering (or epoxy where distros split packages that way) |
| Cairo, Pango, Fontconfig, FreeType, HarfBuzz, librsvg, GLib >= 2.68 | Text/UI rendering and timezone conversion (including libc++ builds) |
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

### Managed deployment

Select the greeter account and its **actual primary group** explicitly. A managed
build uses its dedicated greetd config for helper account lookup, including
calls outside the service environment. It never falls back to another config,
state owner or familiar account name. Keep the default state directory unless
your package also configures the shell's authenticated custom-directory sync.

```sh
meson setup build --prefix=/usr --sysconfdir=/etc \
  -Ddeployment_profile=true \
  -Ddeployment_user=ACCOUNT -Ddeployment_group=PRIMARY_GROUP \
  -Ddeployment_init=systemd -Ddeployment_service_dir=/usr/lib/systemd/system
```

`deployment_init` selects exactly one integration; `none` generates artifacts
without installing a service/config. `deployment_service_dir` is required when
installing an integration. Use the platform's native directory:

| Init | Installed service relative to that directory | Logging / prerequisites |
| --- | --- | --- |
| systemd | `noctalia-greeter.service` | Journal; `deployment_systemd_dependencies` supplies required units. |
| OpenRC | `noctalia-greeter` | Syslog via `deployment_logger`; `deployment_openrc_dependencies` supplies `need` services. |
| runit | `noctalia-greeter/{run,finish,log/run}` | Syslog via `deployment_logger`; `deployment_runit_dependencies` lists absolute paths of already enabled prerequisite services, checked with `sv`. |
| dinit | `noctalia-greeter` | Native log buffer; `deployment_dinit_dependencies` supplies required services. |

Installation adds the common launcher under Meson's `libexecdir` and creates
`<sysconfdir>/greetd/noctalia-greeter.toml` only if missing. It preserves existing
files and symlinks and never enables, starts or restarts services. Mark that
config as a preserved configuration file in your package manager too. Keep one
selected display manager and coordinate its VT/getty policy through the native
platform mechanism; runit service-directory roots and dinit search paths vary.
The systemd unit prepares state in `ExecStartPre` and launches greetd directly,
preserving the platform's SELinux domain transition. SELinux packages must also
label the state directory using the native display-manager policy, including
after boot-time recreation; a native unit drop-in can run `restorecon` after
preparation. Keep enforcing mode enabled during VM acceptance.

Override `deployment_greetd`, `deployment_config`, `deployment_state_dir`,
`deployment_vt` and the two `deployment_*pam_service` values as needed.
`deployment_openrc_run`, `deployment_logger` and `deployment_runit_sv` select
native executable paths. `deployment_pam_dirs` replaces the preparation helper's
PAM lookup directories. Without it, lookup uses the build's sysconfdir,
`/etc/pam.d` and `/usr/lib/pam.d`. No distro or init detection occurs.

Package hooks must:

- Depend on the platform's greetd account provider, or provision a missing
  package-owned disabled account using native account hooks. Preserve existing
  account properties; report unrelated name collisions. Never delete shared
  accounts or state on removal.
- Supply both greetd PAM roles through the platform's reviewed policy, plus its
  D-Bus, session/runtime and seat/device prerequisites. Preparation checks policy
  presence, not successful login. Do not run `setup_greeter_system.sh` or its
  generic PAM patcher from normal package hooks.
- Run the generated launcher's `--prepare-only` mode after account/config/PAM
  installation to initialize missing state without starting greetd. The same
  preparation runs at service startup; ownership conflicts require explicit
  migration. Declare prerequisite services using the inputs above; runit checks
  their readiness without starting or enabling them.

Optional `deployment_sysusers_dir` installs an account declaration only when
`deployment_create_account=true`; use that flag only for an account your package
owns. `deployment_tmpfiles_dir` installs a creation-only state rule for a
compatible tmpfiles implementation. Neither tool is required for shared setup.
Managed builds omit the legacy hardcoded state rule. NixOS packages use
`legacy_tmpfiles=false` and retain the existing declarative greetd/module route.

Native installation is opt-in. Validate the package's actual init, PAM/session,
seat and activation integration in a booted VM before shipping it.
Document the exact service/config selected by your package, next-boot selection
or TTY cutover, status/log access and rollback. Users of a complete integration
should not need manual account creation, ownership changes or PAM patching.

For a nonstandard zoneinfo location, set `timezone_data_dir` at build time.
The Nix package supplies its tzdata path so privileged helpers can validate
named timezones with a clean environment.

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

### Existing custom integrations

Without a managed profile, the legacy resolution order above remains available.
Provision the selected account first, then initialize missing state with its
actual primary group; the helper does not change existing ownership or PAM:

```sh
GREETER_USER=ACCOUNT /usr/bin/noctalia-greeter-apply-appearance --setup-system
```

Pass `GREETD_CONFIG` for a nonstandard legacy config location. For managed builds,
account/config environment overrides must agree with the package-selected
configuration. Existing ownership conflicts need deliberate migration.

### tmpfiles.d

Non-managed builds with `legacy_tmpfiles=true` install
`lib/tmpfiles.d/noctalia-greeter.conf`, which creates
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
