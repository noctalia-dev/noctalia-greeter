# Shared helpers for greetd setup scripts. Source this file; do not execute.

_greetd_setup_lib_dir() {
  cd "$(dirname "${BASH_SOURCE[0]}")" && pwd
}

find_session_bin() {
  local script_dir
  script_dir="$(_greetd_setup_lib_dir)"

  local candidate
  for candidate in \
    "${NOCTALIA_GREETER_SESSION_BIN:-}" \
    "${script_dir}/../../bin/noctalia-greeter-session" \
    /usr/local/bin/noctalia-greeter-session \
    /usr/bin/noctalia-greeter-session \
    "${script_dir}/noctalia-greeter-session" \
    "${script_dir}/../build/noctalia-greeter-session"; do
    if [[ -n "${candidate}" && -x "${candidate}" ]]; then
      echo "${candidate}"
      return 0
    fi
  done
  echo "/usr/bin/noctalia-greeter-session"
}

find_apply_appearance() {
  local script_dir
  script_dir="$(_greetd_setup_lib_dir)"

  local candidate
  for candidate in \
    "${NOCTALIA_GREETER_APPLY_APPEARANCE:-}" \
    "${script_dir}/../../bin/noctalia-greeter-apply-appearance" \
    "${script_dir}/../build/noctalia-greeter-apply-appearance" \
    "${script_dir}/../build-user/noctalia-greeter-apply-appearance" \
    /usr/local/bin/noctalia-greeter-apply-appearance \
    /usr/bin/noctalia-greeter-apply-appearance; do
    if [[ -n "${candidate}" && -x "${candidate}" ]]; then
      echo "${candidate}"
      return 0
    fi
  done
  return 1
}

resolve_greeter_user() {
  if [[ -n "${GREETER_USER:-}" ]]; then
    echo "${GREETER_USER}"
    return 0
  fi

  local helper=""
  if helper="$(find_apply_appearance)"; then
    local user=""
    if user="$("${helper}" --print-greeter-user 2>/dev/null)"; then
      echo "${user}"
      return 0
    fi
  fi

  echo "warn: could not resolve greeter user from greetd config; defaulting to 'greeter'" >&2
  echo "greeter"
}

# Use the same ensure-only state initializer as service startup. Account
# provisioning belongs to the platform; ownership migration is an administrator action.
ensure_greeter_paths() {
  local greeter_user="${1:-greeter}"
  local helper
  if ! helper="$(find_apply_appearance)"; then
    echo "error: noctalia-greeter-apply-appearance not found; build/install first." >&2
    return 1
  fi
  GREETER_USER="${greeter_user}" "${helper}" --setup-system
}

greetd_service_command() {
  if command -v systemctl >/dev/null 2>&1; then
    echo "sudo systemctl enable --now greetd"
    return 0
  fi
  if command -v sv >/dev/null 2>&1; then
    echo "sudo sv restart greetd"
    return 0
  fi
  echo "# enable and restart greetd using your init system"
}

print_greetd_config_commands() {
  local session_bin="$1"
  local greeter_user="$2"
  local service_cmd
  service_cmd="$(greetd_service_command)"

  echo "Configure greetd - copy and paste the block below."
  echo "The selected account '${greeter_user}' must already be supplied by your platform's greetd integration."
  echo "On an existing greetd setup this replaces config.toml (a .bak copy is made first)."
  echo ""
  cat <<EOF
sudo cp -a /etc/greetd/config.toml /etc/greetd/config.toml.bak 2>/dev/null || true
sudo tee /etc/greetd/config.toml >/dev/null <<'GREETD_CONFIG'
[terminal]
vt = 1

[default_session]
command = "${session_bin}"
user = "${greeter_user}"
GREETD_CONFIG

${service_cmd}
EOF
  echo ""
  echo "Optional pinned desktop session (name must match the picker):"
  echo "  command = \"${session_bin} -- --session niri\""
}
