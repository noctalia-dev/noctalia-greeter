# Noctalia Greeter

A minimal login greeter for [greetd](https://github.com/kennylevinsen/greetd) that matches the look and feel of [Noctalia Shell](https://github.com/noctalia-dev/noctalia-shell).

<p><br/></p>

<p align="center">
  <img src="https://assets.noctalia.dev/noctalia-logo.svg?v=2" alt="Noctalia Logo" style="width: 192px" />
</p>

<p><br/></p>

<p align="center">
  <a href="https://github.com/noctalia-dev/noctalia-greeter/commits">
    <img src="https://img.shields.io/github/last-commit/noctalia-dev/noctalia-greeter?style=for-the-badge&labelColor=0C0D11&color=A8AEFF&logo=git&logoColor=FFFFFF&label=commit" alt="Last commit" />
  </a>
  <a href="https://github.com/noctalia-dev/noctalia-greeter/stargazers">
    <img src="https://img.shields.io/github/stars/noctalia-dev/noctalia-greeter?style=for-the-badge&labelColor=0C0D11&color=A8AEFF&logo=github&logoColor=FFFFFF" alt="GitHub stars" />
  </a>
  <a href="https://docs.noctalia.dev">
    <img src="https://img.shields.io/badge/docs-A8AEFF?style=for-the-badge&logo=gitbook&logoColor=FFFFFF&labelColor=0C0D11" alt="Documentation" />
  </a>
  <a href="https://discord.noctalia.dev">
    <img src="https://img.shields.io/badge/discord-A8AEFF?style=for-the-badge&labelColor=0C0D11&logo=discord&logoColor=FFFFFF" alt="Discord" />
  </a>
</p>

## What is Noctalia Greeter?

Noctalia Greeter is the screen you see before your desktop session starts. It lets you pick a user, enter your password, choose a Wayland session, and pick a color scheme - with the same visual language as Noctalia. A [configurable clock](docs/user/configuration.md#clock) uses Noctalia-compatible time/date formats, separate time and date font sizes, and the active greeter palette.

The default UI uses two shared Clock widgets for time/date beside a right-side login card and Noctalia’s current default palette. Configuring both a default user and session enables a compact card without pickers; **Esc** returns to account selection. [Component layout](docs/user/configuration.md#component-layout) supports per-component placement, visibility, rotation, scaling, and flips in `greeter.toml`, with unset fields inherited from `sync.toml`.

[Widget profiles](docs/user/configuration.md#desktop-widgets) can add shared desktop widgets beneath the native login UI. Sysmon samples visible CPU, RAM, and swap requests once per second across outputs. Stickers share validated installed PNGs across outputs. The [constrained helper](docs/user/sync.md#customization-payload) can install customization profiles and managed images; Noctalia customization Apply is still being integrated.

The default date format matches Noctalia (`%A, %x`). When no time locale is inherited, the greeter reads the system locale configuration, then falls back to an installed English locale. See [Clock](docs/user/configuration.md#clock) for locale precedence and overrides.

Long session and color scheme menus fit within the screen and show a scrollbar.
Use the mouse wheel, drag the scrollbar, or navigate with the arrow keys; see
[keyboard and cursor controls](docs/user/input.md#keyboard-controls).

It is built for **greetd**: greetd launches `noctalia-greeter-session`, which starts the bundled wlroots compositor and runs the greeter inside that session.

Pair it with **[Noctalia v5](https://github.com/noctalia-dev/noctalia)** if you want wallpaper and palette synced from the shell settings (optional).

## Get started

Follow the **[installation guide](docs/user/installation.md)**: install a package,
select the login service it provides, and reboot. The guide covers systemd,
OpenRC, runit, dinit, NixOS and switching from another display manager. Packages
that supply only the binaries use the guide's manual greetd setup. If no package
is available, use the separate
**[source-build guide](docs/user/building-from-source.md)** (C++23, Meson >= 1.1; shared UI and widget libraries bundled in `lib/` and `desktop-widgets/`), then return to the
main installation flow.

On Arch Linux, install `noctalia-greeter` from Extra or `noctalia-greeter-git`
from the AUR.

After installation:

- [Configure the greeter](docs/user/configuration.md)
- [Set up optional Sync with Noctalia](docs/user/sync.md)
- [Troubleshoot a login or display problem](docs/user/troubleshooting.md)

Administrator settings in `greeter.toml` survive startup migration, appearance
Sync, and login-screen choices unchanged. Mutable state lives in `sync.toml`.
State initialization creates missing files and preserves existing configuration,
declarative symlinks and ownership; see [initialization](docs/user/installation.md#initialize-greeter-state).
The project's NixOS module prepares missing state automatically before greetd starts.

Configure mouse speed and acceleration under `[pointer]`; see
[Pointer sensitivity](docs/user/input.md#pointer-sensitivity).

Account switching and login cancellation are shared across monitors; see
[Keyboard controls](docs/user/input.md#keyboard-controls).

## Scope

Noctalia Greeter is a **display/login greeter** for greetd. It handles user/session selection and authentication UI.

It is **not** a desktop shell or compositor replacement.

---

## 🤝 Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) for contributor guidance.

See [MAINTAINERS.md](MAINTAINERS.md) for trusted release signers and the signature policy.

---

## License

Distributed under the MIT License. See [LICENSE](LICENSE) for details.

Bundled Wuffs code is available under Apache-2.0 or MIT. See
[packaging notes](PACKAGING.md#vendored-no-system-package) for its license notices.

## Star History

<p align="center">
  <a href="https://github.com/noctalia-dev/noctalia/stargazers">
    <img src="https://api.noctalia.dev/stars-animated/greeter" alt="Star History" />
  </a>
</p>
