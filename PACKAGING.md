# Packaging Noctalia Greeter

> A minimal login greeter for greetd that matches the look and feel of Noctalia Shell.

Version: [`VERSION`](VERSION). License: `MIT AND (Apache-2.0 OR MIT)` with bundled
Wuffs. Preserve the project, `lib/`, `desktop-widgets/`, Wuffs and asset license
notices, including `library/fonts/tabler-icons-license.txt`.

## Build and dependencies

Use Meson >= 1.1, Ninja, pkg-config, Python 3 and a C/C++23 toolchain with
`std::expected` and `std::format`. Git is optional. Include the bundled `lib/`
and `desktop-widgets/` source trees; builds need no Noctalia checkout or fetch.

Required libraries are declared in [meson.build](meson.build):

- Wayland client/server/protocols, **wlroots 0.20**, libinput and libxkbcommon.
- EGL/GLES (or libepoxy), Cairo, Pango, Fontconfig, FreeType, HarfBuzz, librsvg
  and **GLib >= 2.68**.
- libxml2, libwebp, libjxl with `libjxl_threads`, tomlplusplus, nlohmann_json
  and stb providing `stb/stb_image_resize2.h`.

Runtime dependencies also include greetd, its PAM/account provider, D-Bus,
**`dbus-run-session`** (sometimes packaged separately), tzdata, Bash and the
linked shared libraries. Supply the platform's seat/device and session/runtime
providers. Wayland sessions supply `wayland-sessions/*.desktop`; optional X11
support needs `xsessions/*.desktop` and `startx` from xinit. AccountsService is
optional for account metadata/avatars; Polkit is optional for appearance sync.

## Build the service integration

The supplied service adapters are optional; the greeter can also use an existing
greetd service or another init, such as Shepherd. This example installs the
default systemd adapter with the existing `greeter:greeter` account:

```sh
meson setup build --prefix=/usr --sysconfdir=/etc --libexecdir=libexec \
  --buildtype=plain -Ddeployment_profile=true
meson compile -C build
meson test -C build --print-errorlogs
```

**For a non-systemd target, set `-Ddeployment_init=openrc`, `runit`, `dinit`,
or `none` explicitly.** OpenRC/runit/dinit also require `deployment_service_dir`
and native prerequisite settings. `none` is for custom init integrations, such
as Shepherd; it needs no service directory and skips installation of our service,
launcher and greetd config.

For systemd, the unit directory comes from the target's `systemd.pc` variable
`systemdsystemunitdir`. Install that pkg-config metadata in the build environment,
or override it with `-Ddeployment_service_dir=/usr/lib/systemd/system` (adjust for
the target). Explicit overrides always win. Cross-builds use Meson's target
pkg-config configuration; missing metadata requires an override, with no guessed
directory.

Stage `meson install -C build` using your package builder's `DESTDIR`.
Keep `native_optimizations=false` for portable binaries.

If the distro provides a different account or primary group, override
`-Ddeployment_user=...` and `-Ddeployment_group=...` as needed. These select the
existing account; Noctalia never creates users or groups.

The profile installs `/etc/greetd/noctalia-greeter.toml`, the launcher
`/usr/libexec/noctalia-greeter-start`, and one service under
the resolved service directory.
Full options are in [meson_options.txt](meson_options.txt).

For a custom init integration, keep `deployment_profile=true` and use
`-Ddeployment_init=none`. Your package supplies the native service
and installs the generated config and launcher from `build/data/deployment/`;
Meson does not install those files in this mode. Managed helpers still require
the selected config. To retain an existing greetd setup without a managed
profile, leave `deployment_profile=false` (the default); see below.

| `deployment_init`   | Installed service relative to `deployment_service_dir` | Prerequisite input                |
| ------------------- | ------------------------------------------------------ | --------------------------------- |
| `systemd` (default) | `noctalia-greeter.service`                             | `deployment_systemd_dependencies` |
| `openrc`            | `noctalia-greeter`                                     | `deployment_openrc_dependencies`  |
| `runit`             | `noctalia-greeter/{run,finish,log/run}`                | `deployment_runit_dependencies`   |
| `dinit`             | `noctalia-greeter`                                     | `deployment_dinit_dependencies`   |
| `none`              | None; package supplies its own integration             | Package-defined                   |

Set prerequisite arrays for the native D-Bus, seat/runtime and logging services
used by your profile. Runit takes absolute paths of **already enabled** service
directories and checks readiness with `sv`; it does not enable them. OpenRC and
runit use `deployment_logger` for syslog; systemd uses the journal and dinit its
log buffer. Native service directories and dependency names vary by platform.

| Other inputs                                                        | Default / purpose                                                                   |
| ------------------------------------------------------------------- | ----------------------------------------------------------------------------------- |
| `deployment_user`, `deployment_group`                               | `greeter`, `greeter`; override for the native account and its actual primary group  |
| `deployment_greetd`                                                 | `/usr/bin/greetd`; adjust for the native executable                                 |
| `deployment_config`                                                 | `<sysconfdir>/greetd/noctalia-greeter.toml`                                         |
| `deployment_state_dir`                                              | `/var/lib/noctalia-greeter`; see sync restrictions below                            |
| `deployment_vt`                                                     | `1`; coordinate with native getty/display-manager selection                         |
| `deployment_pam_service`                                            | `greetd`, for authenticated user sessions                                           |
| `deployment_greeter_pam_service`                                    | `greetd-greeter`, for the greeter session                                           |
| `deployment_pam_dirs`                                               | Override PAM lookup; otherwise sysconfdir's `pam.d`, `/etc/pam.d`, `/usr/lib/pam.d` |
| `deployment_openrc_run`, `deployment_runit_sv`, `deployment_logger` | Native executable paths                                                             |
| `timezone_data_dir`                                                 | Optional absolute zoneinfo path; leave unset for GLib's normal lookup               |

## Package hooks and service selection

1. **Require the existing account.** Depend on the native greetd account provider
   and ensure the selected non-root account is available before preparation.
   Preserve its properties and use its actual primary GID; report unrelated name
   collisions. Noctalia supplies no account-creation hooks or declarations;
   preparation fails if the selected account is missing.
2. **Supply both PAM roles** through reviewed native policy. Configure login
   sessions' runtime directory and seat/device access through the platform's
   logind/elogind, seatd/runtime, turnstile or equivalent integration. Preparation
   checks that policies exist; it cannot prove successful authentication.
   Do not run `setup_greeter_system.sh` or its generic PAM patcher in package hooks.
3. **Prepare missing state as root**, after account/config/PAM installation:

   ```sh
   /usr/libexec/noctalia-greeter-start --prepare-only
   ```

   Adjust the path if you changed `libexecdir`. Startup repeats this preparation.
   New state uses the selected account and primary group, mode `0750`, with
   config files `0644`. Existing files, symlinks and metadata are preserved;
   ownership conflicts require explicit migration; do not silently change owners.
   Keep mutable state out of the package payload.

4. **Preserve configuration.** Mark `/etc/greetd/noctalia-greeter.toml` as a
   preserved configuration file in your package manager, including on removal.
   Keep it and its parent directories root-controlled, not group/world-writable.
   Meson creates it only when missing. Leave stock `/etc/greetd/config.toml`
   untouched. Managed helper lookup uses the dedicated config; account/config
   environment overrides must agree with it.
5. **Leave activation to native selection.** Installation must not enable,
   start or restart the login service or replace the running display manager.
   Coordinate one selected manager and its VT/getty policy. Document the shipped
   service/config, prerequisites, enablement, logs and rollback in the package's
   user instructions; the [installation guide](docs/user/installation.md) covers
   the upstream service names.
6. **Preserve data on upgrade/removal.** Retain shared accounts and existing
   state, including administrator config symlinks and synced appearance. Use
   native service removal hooks without deleting shared data or resetting user
   choices.

`deployment_tmpfiles_dir` optionally installs a creation-only state rule for a
compatible tmpfiles implementation. The selected account must already exist;
tmpfiles is not required for shared preparation. Managed profiles omit the
legacy hardcoded tmpfiles rule.

**SELinux:** keep the systemd unit's direct greetd `ExecStart` and preflight
`ExecStartPre` so native domain transitions work. Supply native display-manager
file labels for greeter state, including after boot-time recreation. An ordered
`noctalia-greeter.service.d/selinux.conf` drop-in can relabel after preparation
(use the native `restorecon` path):

```ini
[Service]
ExecStartPre=/usr/sbin/restorecon -R /var/lib/noctalia-greeter
```

## Installed files and permissions

Ship the greeter, compositor, session/xsession wrappers, apply helper and
preparation binary installed by Meson, plus the **complete assets tree** under
`<prefix>/share/noctalia-greeter/assets/`. The compositor is required. Keep helper
executables and their parent directories root-owned and not group/world-writable.
Package any greeter launcher to `exec` the final binary: compositor admission
checks require its PID to remain unchanged.

The generated greetd config runs `noctalia-greeter-session`, which starts the
compositor and UI. Custom integrations must use that wrapper too; environment
assignments in greetd commands need `env`, not shell assignment syntax.

For packages retaining their own greetd integration, omit the managed profile,
supply native config/PAM/service wiring, and initialize missing state as root:

```sh
GREETER_USER=greeter /usr/bin/noctalia-greeter-apply-appearance --setup-system
```

Set the real account and, if needed, `GREETD_CONFIG`. Disable or adapt
`legacy_tmpfiles` unless its hardcoded `greeter:greeter` ownership matches your
policy. NixOS uses the [existing module](nix/nixos-module.nix) and
`legacy_tmpfiles=false`; do not add a second login service alongside it.

## Optional appearance sync

Ship the apply helper and
`share/polkit-1/actions/org.noctalia.greeter.apply-appearance.policy` in polkitd's
loaded action directory, normally `/usr/share/polkit-1/actions`, and depend on
both Polkit and `pkexec` where split. A policy under `/usr/local/share` may not
be discovered.

Keep administrator authentication as the default. The constrained action
`org.noctalia.greeter.sync-appearance` authorizes only `--sync`; the legacy
positional helper must remain administrator-authenticated. Never grant that
legacy action passwordless access or enable passwordless sync from package
hooks. Authorization is an explicit administrator choice through the installed
CLI or NixOS module; see the [sync guide](docs/user/sync.md#authorization).

Constrained sync requires a private `/run/user/<uid>` runtime directory and
uses only `/var/lib/noctalia-greeter`. A custom state directory must use the
administrator-authenticated legacy sync route and consistently forward its
state override through the privilege boundary.

## Package validation

Test every shipped init/PAM/seat profile in a booted native VM, with SELinux
enforcing where applicable. Verify cold boot, password login, desktop runtime,
logout, stop/restart, console recovery and upgrade/removal preservation. Test
the actual package artifact, including existing accounts and declarative config
symlinks. User configuration belongs in the [user docs](docs/user/), not package
hooks.
