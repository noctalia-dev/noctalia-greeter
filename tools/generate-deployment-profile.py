#!/usr/bin/env python3
"""Render build-only deployment artifacts without inspecting or changing the host."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import shlex


TEMPLATES = {
    'greetd.toml.in': 'noctalia-greeter.toml',
    'sysusers.conf.in': 'noctalia-greeter.sysusers',
    'tmpfiles.conf.in': 'noctalia-greeter.tmpfiles',
    'start.in': 'noctalia-greeter-start',
    'systemd.service.in': 'noctalia-greeter.service',
    'openrc.in': 'noctalia-greeter',
    'runit.run.in': 'noctalia-greeter.run',
    'dinit.in': 'noctalia-greeter.dinit',
}
EXECUTABLES = {'start.in', 'openrc.in', 'runit.run.in'}


def quoted(value: str) -> str:
    return json.dumps(value, ensure_ascii=False)


def substitutions(args: argparse.Namespace) -> dict[str, str]:
    for field in ('user', 'group'):
        value = getattr(args, field)
        pattern = r'[A-Za-z_][A-Za-z0-9_.-]*\$?'
        if args.create_account:
            pattern = r'[A-Za-z_][A-Za-z0-9_-]{0,30}'
        if re.fullmatch(pattern, value) is None:
            raise ValueError(f'{field} must be an account name supported by the selected declarations')
    for field in ('pam_service', 'greeter_pam_service'):
        if re.fullmatch(r'[A-Za-z0-9_][A-Za-z0-9_.-]*', getattr(args, field)) is None:
            raise ValueError(f'{field} must be a PAM service name without path components')
    if args.user == 'root' or args.group == 'root':
        raise ValueError('the greeter must use an unprivileged account and primary group')
    if not 1 <= args.vt <= 63:
        raise ValueError('vt must be between 1 and 63')
    for field in ('greetd', 'session', 'prepare', 'launcher', 'config', 'state_dir', 'openrc_run'):
        value = getattr(args, field)
        if not value.startswith('/') or any(ord(char) < 32 or ord(char) == 127 for char in value):
            raise ValueError(f'{field} must be an absolute path without control characters')
        if '..' in Path(value).parts:
            raise ValueError(f'{field} must not contain parent-directory components')
    if any(char.isspace() for char in args.openrc_run):
        raise ValueError('openrc_run must be usable as a shebang interpreter')

    dependencies = {}
    for field in ('openrc_dependencies', 'dinit_dependencies'):
        names = getattr(args, field).split(',') if getattr(args, field) else []
        if any(re.fullmatch(r'[A-Za-z0-9_][A-Za-z0-9_.@:-]*', name) is None for name in names):
            raise ValueError(f'{field} must contain comma-separated native service names')
        dependencies[field] = names

    # greetd runs the command through a shell; TOML and shell quoting are distinct.
    command = shlex.quote(args.session)
    account = ''
    if args.create_account:
        account = (
            f'g {args.group} -\n'
            f'u {args.user} -:{args.group} "Noctalia greeter" '
            f'{quoted(args.state_dir.replace("%", "%%"))} -'
        )
    return {
        'VT': str(args.vt),
        'USER': args.user,
        'GROUP': args.group,
        'USER_TOML': quoted(args.user),
        'PAM_TOML': quoted(args.pam_service),
        'GREETER_PAM_TOML': quoted(args.greeter_pam_service),
        'SESSION_TOML': quoted(command),
        'STATE_TMPFILES': quoted(args.state_dir.replace('%', '%%')),
        'ACCOUNT_DECLARATION': account,
        'CONFIG_SH': shlex.quote(args.config),
        'STATE_SH': shlex.quote(args.state_dir),
        'PREPARE_SH': shlex.quote(args.prepare),
        'GREETD_SH': shlex.quote(args.greetd),
        'GROUP_SH': shlex.quote(args.group),
        'LAUNCHER_SH': shlex.quote(args.launcher),
        'LAUNCHER_OPENRC': shlex.quote(shlex.quote(args.launcher)),
        'LAUNCHER_SYSTEMD': quoted(args.launcher.replace('%', '%%').replace('$', '$$')),
        'LAUNCHER_DINIT': quoted(args.launcher.replace('$', '$$')),
        'OPENRC_RUN': args.openrc_run,
        'OPENRC_DEPENDENCIES': ('    need ' + ' '.join(dependencies['openrc_dependencies'])
                                if dependencies['openrc_dependencies'] else ''),
        'DINIT_DEPENDENCIES': '\n'.join('depends-on = ' + name for name in dependencies['dinit_dependencies']),
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--template-dir', type=Path, required=True)
    parser.add_argument('--output-dir', type=Path, required=True)
    for field in ('user', 'group', 'greetd', 'session', 'prepare', 'launcher', 'config',
                  'state-dir', 'pam-service', 'greeter-pam-service', 'openrc-run',
                  'openrc-dependencies', 'dinit-dependencies'):
        parser.add_argument('--' + field, required=True)
    parser.add_argument('--vt', type=int, required=True)
    parser.add_argument('--create-account', action='store_true')
    args = parser.parse_args()
    try:
        values = substitutions(args)
        # Render everything before touching output, including validating all placeholders.
        rendered = {
            source: re.sub(r'@([A-Z_]+)@', lambda match: values[match[1]],
                           (args.template_dir / source).read_text())
            for source in TEMPLATES
        }
    except (ValueError, KeyError, OSError) as error:
        parser.error(str(error))
    args.output_dir.mkdir(parents=True, exist_ok=True)
    for source, contents in rendered.items():
        destination = args.output_dir / TEMPLATES[source]
        destination.write_text(contents)
        destination.chmod(0o755 if source in EXECUTABLES else 0o644)


if __name__ == '__main__':
    main()
