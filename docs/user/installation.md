---
title: Installation
description: Install Noctalia Greeter from distribution packages, NixOS, or source and connect it to greetd.
sidebar:
  order: 1
---
import { Tabs, TabItem } from '@astrojs/starlight/components';

For most users, the shortest path is to install a distribution package, point
greetd at the installed session wrapper, and then switch display managers. The
steps below put those changes in the order they should be made.

## 1. Check prerequisites and choose an installation method

Every installation needs **greetd** and **D-Bus** on the machine where the
greeter runs. Install desktop sessions such as niri or Hyprland separately.

Choose the method for your system:

- [Install a distribution package](#2-install-noctalia-greeter) on Arch Linux,
  CachyOS, KaOS, Fedora, openSUSE, Debian, or Ubuntu.
- [Build from source](building-from-source.md) if no package is available.
- Follow the separate [NixOS declarative setup](#nixos-declarative-setup) on
  NixOS. Do not follow the imperative service steps in sections 3–6.

Sections 3–6 assume systemd. With another init system, configure greetd in
section 3, then skip to [Other init systems](#other-init-systems).

:::note[Package ownership]
The Noctalia team maintains the source build, project flake, and
`noctalia-greeter-git` AUR package.
Distribution packages and packages from other repositories follow their
maintainers' own packaging processes. Review a third-party repository before
installing from it.
:::

## 2. Install Noctalia Greeter

Use one of the package options below. After it finishes, continue to
[Configure greetd](#3-configure-greetd).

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
session wrapper and state directory. These packages leave greetd's
configuration, PAM stack, and service management to you. After an upgrade,
restart greetd when you are ready to use the new binaries.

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
## 3. Configure greetd

If using the Debian or Ubuntu packages, `greetd` will have already been
configured, so skip this step and proceed to
[Replace the current display manager safely](#4-replace-the-current-display-manager-safely).

greetd must launch **`noctalia-greeter-session`**, not the
`noctalia-greeter` executable. Find the wrapper installed on your system:

```sh
command -v noctalia-greeter-session
```

Open `/etc/greetd/config.toml` and merge the following values into its existing
`[default_session]` section. Do not blindly overwrite an existing greetd
configuration:

```toml
[default_session]
command = "/usr/bin/noctalia-greeter-session"
user = "greeter"
```

Replace `command` with the full path reported above. Distribution packages
commonly install it under `/usr/bin`; the path may differ for another prefix.
Keep the existing greeter account if your configuration uses a user other than
`greeter`.

The session wrapper creates `/tmp/noctalia-runtime-<uid>` with mode `0700` for
that account. It reuses an existing real directory owned by the same UID,
restoring its mode to `0700`. A symlink, plain file or directory owned by another
UID stops startup before the compositor launches. The wrapper clears inherited
`WAYLAND_DISPLAY` and starts a private compositor session.

Some packages configure greetd automatically. In that case, verify that the
existing `command` points to `noctalia-greeter-session` and leave the rest of
the configuration intact.

### Initialize greeter state

Some packages and declarative modules prepare greeter state automatically.
If yours does, verify its configured account and state directory. Otherwise,
initialize the state after configuring greetd's session user. Packages using a
dedicated Noctalia deployment resolve the account from that deployment's greetd
config, including when a helper runs outside the login service.

The shipped tmpfiles rule creates `/var/lib/noctalia-greeter` with mode `0750`
and ownership `greeter:greeter` on systems that process it. If greetd uses a
different greeter account, create `/etc/tmpfiles.d/noctalia-greeter.conf` with
this line, replacing `ACCOUNT` and `GROUP` with that account's name and primary
group:

```text
d /var/lib/noctalia-greeter 0750 ACCOUNT GROUP -
```

On systemd, apply the override so the directory has the right owner now and
after reboot:

```sh
sudo systemd-tmpfiles --create noctalia-greeter.conf
```

Create missing configuration files:

```sh
sudo noctalia-greeter-apply-appearance --setup-system
```

This creates missing state without editing PAM. New directories use mode `0750`
and new files use `0644`, owned by the greeter account and its actual primary
group. Existing files, permissions and root-controlled declarative symlinks are
preserved, including configuration with errors. Repair invalid settings using
the greeter's diagnostics. For older installations, missing `sync.toml` is left
to the runtime loader so initialization does not block its existing migration.

Changing accounts requires deliberate ownership migration; setup reports
conflicting ownership instead of taking existing state over. Update the tmpfiles
override and ownership of the state directory and account-owned mutable files,
preserving administrator-managed configuration and symlink targets. Existing
state-directory ownership takes precedence over greetd's configuration in this
legacy helper. Select the intended account explicitly when initializing it:

```sh
sudo env GREETER_USER=ACCOUNT noctalia-greeter-apply-appearance --setup-system
```

## 4. Replace the current display manager safely

:::caution
Changing display managers can stop the graphical login immediately. Before
continuing, switch to a TTY or keep another root-capable shell open so you can
recover if greetd does not start.
:::

On a systemd distribution, first identify the display manager currently behind
the `display-manager.service` alias:

```sh
systemctl status display-manager.service
```

Service unit names vary. The actual unit may be `gdm.service`, `sddm.service`,
`lightdm.service`, or something else. Disable the unit shown on your system;
do not copy one of these examples without checking:

```sh
sudo systemctl disable --now UNIT.service
```

If no other display manager is installed or enabled, there is nothing to
disable. Do not leave another display manager enabled alongside greetd: both
can compete for the login screen on the next boot.

## 5. Enable greetd

After the previous display manager is disabled, enable and start greetd:

```sh
sudo systemctl enable --now greetd
```

## 6. Reboot and verify

Reboot to confirm greetd starts cleanly:

```sh
sudo reboot
```

The Noctalia Greeter login screen should appear and list the desktop sessions
installed on the system. If it does not, return to the TTY or root shell you
kept available and inspect greetd:

```sh
systemctl status greetd
```

See [Troubleshooting](troubleshooting.md) for recovery steps and logging
details.

## NixOS declarative setup

NixOS users should configure both the package and display-manager selection in
their system configuration. Do not use the imperative systemd cutover from
sections 4–5. Keep a TTY or another root-capable shell available while applying
the change. Remove or disable any other display-manager module in the same
configuration, enable exactly one Noctalia Greeter module, and rebuild the
system through the normal NixOS workflow.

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
reports existing ownership conflicts without taking the files over. The two modules use
different option paths and cursor-theme interfaces, so enable only one.

Rebuild and reboot through the normal NixOS workflow to verify that the greeter
starts and lists the installed desktop sessions.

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

If no package is available for your distribution, follow
[Building from source](building-from-source.md). After installing, return to
[Configure greetd](#3-configure-greetd) to complete the setup.

## Other init systems

Disable any other display manager through your init system before enabling its
greetd service. Service setup varies by distribution.

On runit, restart greetd after changing `/etc/greetd/config.toml`:

```sh
sudo sv restart greetd
```

On systemd, restart greetd after later configuration changes with:

```sh
sudo systemctl restart greetd
```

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
