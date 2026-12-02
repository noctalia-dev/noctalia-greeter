{ nixpkgs }:
let
  evaluate = extra: (import (nixpkgs + "/nixos/lib/eval-config.nix") {
    system = "x86_64-linux";
    modules = [
      ../nix/nixos-module.nix
      ({ pkgs, ... }: {
        system.stateVersion = "26.05";
        services.displayManager.noctalia-greeter = {
          enable = true;
          package = pkgs.writeShellScriptBin "noctalia-greeter-session" "exit 0";
          settings.session.default = "test-session";
        };
      })
      extra
    ];
  }).config;
  default = evaluate { };
  custom = evaluate {
    services.greetd.settings.default_session.user = "site-greeter";
    users.users.site-greeter = { isSystemUser = true; group = "site-primary"; };
    users.groups.site-primary = { };
  };
  root = evaluate { services.greetd.settings.default_session.user = "root"; };
  state = custom.systemd.tmpfiles.settings."10-noctalia-greeter";
in
assert default.services.greetd.enable;
assert !builtins.hasAttr "noctalia-greeter" default.systemd.services;
assert !default.systemd.services.greetd.restartIfChanged;
assert builtins.match ".*GREETER_USER=site-greeter.*--setup-system.*" custom.systemd.services.greetd.preStart != null;
assert state."/var/lib/noctalia-greeter".d.user == ":site-greeter";
assert state."/var/lib/noctalia-greeter".d.group == ":site-primary";
assert state."/var/lib/noctalia-greeter".d.mode == ":0750";
assert state."/var/lib/noctalia-greeter/greeter.toml" ? "L+";
assert builtins.any (entry: !entry.assertion && builtins.match "noctalia-greeter: configure.*" entry.message != null) root.assertions;
{ passed = true; }
