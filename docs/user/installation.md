---
title: Installation
description: Install Noctalia Greeter from distribution packages, NixOS, or source and connect it to greetd.
sidebar:
  order: 1
---
import { Tabs, TabItem } from '@astrojs/starlight/components';

Install the package, select the login service it provides, and reboot. A package
with complete greetd integration depends on the platform's greeter account and
prepares configuration, PAM and state. Noctalia does not create accounts;
skip the manual setup sections when your package provides this integration.

Packages differ. Use the service named by your package's instructions:
`noctalia-greeter` for a dedicated integration, or `greetd` when the package
configures greetd's existing service.

## 1. Check prerequisites and choose an installation method

Every installation needs **greetd** and **D-Bus** on the machine where the
greeter runs. Install desktop sessions such as niri or Hyprland separately.

Choose the method for your system:

- [Install a distribution package](#2-install-noctalia-greeter) on Arch Linux,
  CachyOS, KaOS, Fedora, openSUSE, Debian, or Ubuntu.
- [Build from source](building-from-source.md) if no package is available.
- Follow the separate [NixOS declarative setup](#nixos-declarative-setup) on
  NixOS. It manages greetd declaratively; skip sections 3–6.

The service-selection steps cover systemd, OpenRC, runit and dinit. Use the init
system your distribution runs; an installed service-management command does not
identify the active init.

:::note[Package ownership]
The Noctalia team maintains the source build, project flake, and
`noctalia-greeter-git` AUR package.
Distribution packages and packages from other repositories follow their
maintainers' own packaging processes. Review a third-party repository before
installing from it.
:::

## 2. Install Noctalia Greeter

Use one of the package options below, then
[choose the service](#3-choose-the-service-provided-by-your-package).

### Arch Linux

Tagged releases are available from Arch Linux's official
[Extra repository](https://archlinux.org/packages/extra/x86_64/noctalia-greeter/).
Install the stable package with:

```sh
sudo pacman -Syu noctalia-greeter
```

Development snapshots from `main` remain available as
[`noctalia-greeter-git`](https://aur.archlinux.org/packages/noctalia-greeter-git)
in the AUR. Install them with an AUR helper, for example:

```sh
paru -S noctalia-greeter-git
```

The development package replaces the stable package. Both use the same greetd
session wrapper and state directory. Check the installed package's setup notes
for its greetd integration. If it supplies only the greeter binaries, follow
[manual setup](#manual-greetd-configuration). Apply upgrades to the running login
service when you are ready to restart it or reboot.

Optional packages are `polkit` for appearance-sync authorization and
`xorg-xinit` for X11 sessions. `noctalia-git` also satisfies the optional
`noctalia` dependency for wallpaper and palette sync.

### CachyOS

Noctalia Greeter is available from the
[official CachyOS repository](https://packages.cachyos.org/package/cachyos/x86_64/noctalia-greeter):

```sh
sudo pacman -Syu noctalia-greeter
```

### KaOS

Noctalia Greeter is available from the
[KaOS `apps` repository](https://kaosx.us/packages/packages.php?exact=1&search=noctalia-greeter):

```sh
sudo pacman -Syu noctalia-greeter
```

### Fedora

For Fedora 44 and newer, tagged releases are available from the
community-maintained [Terra repository](https://terrapkg.com). Add Terra, then
install the greeter:

```sh
sudo dnf install --nogpgcheck --repofrompath 'terra,https://repos.fyralabs.com/terra$releasever' terra-release
sudo dnf install noctalia-greeter
```

Automated development snapshots are also available from the
[LionHeartP Copr](https://copr.fedorainfracloud.org/coprs/lionheartp/Hyprland/).
The snapshot package is being renamed to distinguish it from stable builds, so
check the Copr package page for its current name. Fedora's default repositories
do not currently carry Noctalia Greeter.

### openSUSE

Noctalia Greeter is available from the [official openSUSE repository](https://build.opensuse.org/package/show/openSUSE:Factory/noctalia-greeter):

```sh
sudo zypper refresh
sudo zypper install noctalia-greeter
```

The development snapshots from `main` branch is also available via
[home:neifua:Noctalia](https://build.opensuse.org/package/show/home:neifua:Noctalia)
OBS repository as
[`noctalia-greeter-git`](https://build.opensuse.org/package/show/home:neifua:Noctalia/noctalia-greeter-git),
to install it:

**Step 1**: Add the OBS repository

<Tabs>
  <TabItem label="Tumbleweed">
    ```bash
	sudo zypper addrepo --refresh --name 'Noctalia Project' https://download.opensuse.org/repositories/home:neifua:Noctalia/openSUSE_Tumbleweed/home:neifua:Noctalia.repo
    ```
  </TabItem>
  <TabItem label="Slowroll">
    ```bash
	sudo zypper addrepo --refresh --name 'Noctalia Project' https://download.opensuse.org/repositories/home:neifua:Noctalia/openSUSE_Slowroll/home:neifua:Noctalia.repo
    ```
  </TabItem>
</Tabs>

**Step 2**: Refresh and install noctalia-greeter-git

```bash
sudo zypper refresh
sudo zypper install noctalia-greeter-git
```
:::note
`noctalia-greeter` is only available for **Tumbleweed** and **Slowroll**.
:::

### Debian and Ubuntu

The community-maintained Noctalia APT repository provides `noctalia-greeter`
for Debian Trixie, Debian Sid, and Ubuntu 26.04 and 26.10. Follow the shared
[Debian repository setup instructions](https://docs.noctalia.dev/noctalia/getting-started/installation/#debian),
then install:

<Tabs>
<TabItem label="Debian Trixie">
```sh
sudo apt update
sudo apt install -t trixie-backports noctalia-greeter
```
</TabItem>
<TabItem label="Debian Sid or Ubuntu 26.04 or 26.10">
```sh
sudo apt update
sudo apt install noctalia-greeter
```
</TabItem>
</Tabs>

## 3. Choose the service provided by your package

| Package setup | Service to select | Additional setup |
| --- | --- | --- |
| Dedicated Noctalia integration | `noctalia-greeter` | Use its packaged config and account/state/PAM setup. |
| Package already configures greetd for Noctalia | `greetd` | Keep that configuration. |
| Greeter binaries only, or a default source build | `greetd` | Complete [manual configuration](#manual-greetd-configuration) first. |

Use a dedicated service only when your package provides and documents it.
Installing the binaries alone does not select a login manager. Keep one selected
service, including when changing between stock greetd and the dedicated Noctalia
service.

A dedicated integration normally uses `/etc/greetd/noctalia-greeter.toml`;
stock greetd commonly uses `/etc/greetd/config.toml` or `/etc/greetd/greetd.conf`.
Your package may select another path. Use the config chosen by that service.
These are greetd's session settings, separate from the greeter's UI settings in
`/var/lib/noctalia-greeter/greeter.toml`.

## 4. Replace the current display manager safely

Keep access to a working TTY or another root-capable shell, and record the
current display manager's service name and boot selection for recovery.
Deselect it before selecting the new one; two login managers can compete for
the same VT and display devices. Use the package's display-manager selector
when it provides one.

For systemd and standalone OpenRC services, the next section changes the boot
selection and leaves the current desktop running until reboot. runit and dinit
activation can start a service immediately; make those initial changes from a
TTY using your package's documented cutover procedure.

<a id="5-enable-greetd"></a>

## 5. Enable the selected service

The commands below use our default service name, `noctalia-greeter`. Packages
that configure stock greetd use `greetd`; NixOS follows its declarative section.
Deselect your previous display manager first, unless this same service already
runs Noctalia.

<Tabs>
<TabItem label="systemd">
Identify the real unit behind the current alias:

```sh
systemctl status display-manager.service
```

Run `sudo systemctl disable` followed by the existing manager's unit name shown
there, then enable Noctalia for the next boot:

```sh
sudo systemctl enable noctalia-greeter.service
```

If enablement reports a conflicting display-manager alias, check the old
selection before retrying. These commands do not stop or start the live service;
[systemctl's enable/disable operations](https://www.freedesktop.org/software/systemd/man/latest/systemctl.html#Unit%20File%20Commands)
change its boot selection without `--now`.
</TabItem>
<TabItem label="OpenRC">
Check the current runlevel services with `rc-update show`. Remove the previous
manager using `sudo rc-update del` followed by its service name and runlevel,
then add Noctalia to `default`:

```sh
sudo rc-update add noctalia-greeter default
```

[rc-update](https://github.com/OpenRC/openrc/blob/master/man/rc-update.8)
changes runlevel membership. Keep the current desktop running and reboot after
selection. Some distributions use a shared display-manager selector; configure
that selector according to the package's instructions.
</TabItem>
<TabItem label="runit">
Use the service directories documented by your package. Adding a service to
the active supervision tree can start it immediately; the
[Void service handbook](https://docs.voidlinux.org/config/services/index.html)
illustrates this behavior, but directory layouts vary between distributions.

From a TTY, stop and deselect the previous display manager, then enable the
`noctalia-greeter` service using the distribution's service-directory mechanism.
Ensure its required session, seat and logging services are enabled too. Check it
with:

```sh
sudo sv status noctalia-greeter
```

Reboot after the cutover to verify normal startup.
</TabItem>
<TabItem label="dinit">
Use the package's documented offline selection procedure when available.
Ordinary [dinitctl enable](https://davmac.org/projects/dinit/man-pages-html/dinitctl.8.html)
can start a service when its boot target is active.

To make the initial switch from a TTY, stop and deselect the previous display
manager, then enable Noctalia:

```sh
sudo dinitctl -s enable noctalia-greeter
```

This can start Noctalia immediately. Reboot afterward to verify normal startup.
</TabItem>
</Tabs>

## 6. Reboot and verify

```sh
sudo reboot
```

Confirm that the login screen appears, lists your installed desktop sessions,
and lets you log in and log out back to the greeter. Check the selected service
using [status and logs](troubleshooting.md#logging) if startup fails.
[Recovery instructions](troubleshooting.md#return-to-the-previous-display-manager)
help restore the previous login manager.

## NixOS declarative setup

NixOS users should configure both the package and display-manager selection in
their system configuration. Do not use the imperative systemd cutover from
sections 4–5. Keep a TTY or another root-capable shell available while applying
the change. Remove or disable any other display-manager module in the same
configuration and choose either the nixpkgs module or the project flake module
below.

### nixpkgs module

Noctalia Greeter is packaged in
[nixpkgs unstable](https://search.nixos.org/packages?channel=unstable&show=noctalia-greeter&query=noctalia-greeter).
The nixpkgs module installs the package, enables greetd, Polkit, and
AccountsService, and configures the greeter session:

```nix
services.displayManager.noctalia-greeter = {
  enable = true;
  settings = {
    cursor.size = 24;
    keyboard.layout = "us";
  };
  cursorTheme = {
    package = pkgs.bibata-cursors;
    name = "Bibata-Modern-Ice";
  };
};
```

### Project flake module

The project flake is an alternative for channels that do not yet contain the
package or for following the greeter repository directly. Add it to
`flake.nix`:

```nix
inputs.noctalia-greeter = {
  url = "github:noctalia-dev/noctalia-greeter";
  inputs.nixpkgs.follows = "nixpkgs";
};
```

Import `inputs.noctalia-greeter.nixosModules.default`, then enable the project
module:

```nix
services.displayManager.noctalia-greeter = {
  enable = true;
  settings = {
    cursor = {
      theme = "Bibata-Modern-Ice";
      size = 24;
      path = pkgs.bibata-cursors;
    };
  };
};
```

The project module enables greetd, AccountsService, and Polkit, and configures
greetd to launch the packaged `noctalia-greeter-session`. It prepares missing
state before startup using the selected account's actual primary group, and
reports existing ownership conflicts without taking the files over. The project
module replaces the nixpkgs module. Both use
`services.displayManager.noctalia-greeter`; their extra options can differ.

For the initial display-manager change, use your usual configuration/flake
arguments with `boot` to build the next boot configuration:

```sh
sudo nixos-rebuild boot
sudo reboot
```

The [boot action](https://nixos.org/manual/nixos/stable/#sec-changing-config)
applies the new login selection at reboot. Verify login and logout, then
continue using your usual NixOS configuration workflow. If startup fails, boot a
previous generation and correct the display-manager selection declaratively.

## GNU Guix declarative setup

Noctalia greeter is available in the third-party [`midnight`](https://codeberg.org/stampede/midnight) guix channel. To use it, add the following channel to your channels list in `~/.config/guix/channels.scm`:

```scheme
(channel
    (name 'midnight)
    (url "https://codeberg.org/stampede/midnight.git")
    (branch "main")
    (introduction
        (make-channel-introduction
            "d97d1568954cfcbf543c9fcdfd5771e2b730ae19"
            (openpgp-fingerprint
                "640A 2C3C E948 22D3 394B 40C3 CAFA EECA 00FF 9B1E"))))
```

Then, add `(midnight services noctalia-greeter)` to your list of imported modules

For Noctalia greeter to work correctly, you have to:
1. Add and configure the `greetd-service-type` to use `greetd-noctalia-greeter-session`,
2. Add `elogind-service-type`, and `polkit-service-type`,
3. Add the `noctalia-greeter-service-type`, which sets up the state directory, manages `greeter.toml` config file, adds the Polkit actions, and automatically adds the `noctalia-greeter` package to the system profile,
4. Finally, remove any service that would conflict with greetd, like `mingetty-service-type` which is provided by `%base-services`, or SDDM/GDM which are provided by `%desktop-services`

An example `services` section of the system configuration would look something like this:

```scheme
(services
    (append
        (modify-services %base-services
            (delete mingetty-service-type))
        
        (list
            (service polkit-service-type) ; omit if using %desktop-services
            (service elogind-service-type) ; omit if using %desktop-services
            
            (service noctalia-greeter-service-type
                (noctalia-greeter-configuration
                    (cursor (noctalia-greeter-cursor-configuration
                        (package bibata-cursor-theme)
                        (theme "Bibata-Modern-Ice")
                        (size 24)))
                    (passwordless-sync-users '("username"))
                    (config-file (list (local-file "./files/greeter.toml")))))
            
            (service greetd-service-type
                (greetd-configuration
                    (greeter-supplementary-groups '("video" "input"))
                    (terminals
                        (list
                            (greetd-terminal-configuration
                                (extra-shepherd-requirement '(elogind))
                                (terminal-vt "1")
                                (terminal-switch #t)
                                (default-session-command (greetd-noctalia-greeter-session)))
                            (greetd-terminal-configuration (terminal-vt "2"))
                            (greetd-terminal-configuration (terminal-vt "3"))
                            (greetd-terminal-configuration (terminal-vt "4"))
                            (greetd-terminal-configuration (terminal-vt "5"))
                            (greetd-terminal-configuration (terminal-vt "6")))))))))
```

## Build from source

Follow [Building from source](building-from-source.md), then complete
[manual greetd configuration](#manual-greetd-configuration) for a default build.

<a id="3-configure-greetd"></a>

## Manual greetd configuration

Use this section for a binaries-only package, a default source build or an
existing custom greetd deployment. Packages/modules that already configure
Noctalia can proceed with their selected service.

Find the installed wrapper:

```sh
command -v noctalia-greeter-session
```

Use the existing unprivileged greeter account supplied by your distribution's
greetd integration. Its name can differ from `greeter`; keep its account
properties and actual primary group. Merge the following into the config your
greetd service uses, replacing the path and `ACCOUNT`:

```toml
[default_session]
command = "/usr/bin/noctalia-greeter-session"
user = "ACCOUNT"
```

The command must launch the session wrapper. Do not put bare environment
assignments before it; a custom manual command needing assignments uses `env`.
Keep the rest of the greetd configuration and the distribution's PAM/session
policy intact. The wrapper starts a private compositor and uses
`/tmp/noctalia-runtime-<uid>`; see [runtime-directory diagnostics](troubleshooting.md#runtime-directory-is-not-owned-by-the-greeter)
if that path prevents startup.

### Initialize greeter state

For a manual integration, initialize missing state after choosing its account:

```sh
sudo env GREETER_USER=ACCOUNT noctalia-greeter-apply-appearance --setup-system
```

The helper creates missing state with the account's actual UID/primary GID,
using mode `0750` for new directories and `0644` for new files. It does not edit
PAM, rewrite existing settings, replace declarative symlinks or change existing
ownership. Conflicts require deliberate migration; preserve administrator-owned
config and symlink targets when correcting affected mutable state.

Packages with startup preparation and the project NixOS module initialize state
automatically. For a managed package, the account override must match its
selected greetd config. Optional UI-config errors remain available through the
greeter's diagnostics.

### Legacy tmpfiles and custom accounts

Some manual/older installs include a tmpfiles rule hardcoded to `greeter:greeter`.
Check the installed rule if your account differs: it can reset ownership on
reboot. Override that legacy rule using the actual account and primary group:

```text
# /etc/tmpfiles.d/noctalia-greeter.conf
d /var/lib/noctalia-greeter 0750 ACCOUNT GROUP -
```

On systems using systemd-tmpfiles, apply the corrected rule with
`sudo systemd-tmpfiles --create noctalia-greeter.conf`. That intentionally updates
the directory's ownership; review it when migrating accounts. Without tmpfiles,
the helper above creates missing state. Managed packages supply their own
matching state setup.

Return to [display-manager selection](#4-replace-the-current-display-manager-safely)
when manual configuration is ready.

<a id="other-init-systems"></a>

## Apply later changes

Restart the service selected during installation when you are ready to apply
changes to the login environment. A display-manager restart can interrupt a
graphical session; use a TTY. These commands use our default dedicated service:

| Init | Restart |
| --- | --- |
| systemd | `sudo systemctl restart noctalia-greeter.service` |
| OpenRC | `sudo rc-service noctalia-greeter restart` |
| runit | `sudo sv -w 30 restart noctalia-greeter` |
| dinit | `sudo dinitctl -s restart noctalia-greeter` |

An existing stock-greetd setup uses `greetd` as the service name.
On NixOS, update the declarative settings and rebuild for the next boot; reboot
to apply them. See [NixOS setup](#nixos-declarative-setup).

## Optional next steps

- Install and enable **accountsservice** (usually the `accounts-daemon`
  service) to show user avatars. A fallback appears when it is unavailable or
  no `IconFile` is set.
- Adjust the greeter in [Configuration](configuration.md), including the
  initial desktop session or user.
- Set up optional appearance sharing in
  [Sync with Noctalia](sync.md). That guide is the source of truth for
  compatibility, authorization, and security details.
- See [Displays](displays.md) and [Input and keyboard](input.md) for
  platform-specific customization.
