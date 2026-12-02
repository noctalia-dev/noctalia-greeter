"""Exercise profile generation and launcher handoff without touching host services."""

from __future__ import annotations

import configparser
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile
import tomllib
import unittest


ROOT = Path(__file__).resolve().parents[1]
GENERATOR = ROOT / 'tools/generate-deployment-profile.py'
TEMPLATES = ROOT / 'data/deployment'
PYTHON = sys.executable
MESON = shutil.which('meson')


class ProfileTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory(prefix="noctalia deployment ' ")
        self.addCleanup(self.temporary.cleanup)
        self.directory = Path(self.temporary.name)
        self.output = self.directory / 'generated'
        self.values = {
            'user': '_site-greeter',
            'group': 'site-primary',
            'greetd': str(self.directory / "bin/greetd ' daemon"),
            'session': str(self.directory / "bin/greeter ' session"),
            'prepare': str(self.directory / "bin/prepare ' helper"),
            'launcher': str(self.directory / 'libexec/noctalia-greeter-start'),
            'config': str(self.directory / "etc/greetd/private '$config%.toml"),
            'state-dir': str(self.directory / 'state $literal %'),
            'vt': '7',
            'pam-service': 'site-login',
            'greeter-pam-service': 'site-greeter',
            'openrc-run': '/usr/bin/openrc-run',
            'openrc-dependencies': 'localmount',
            'dinit-dependencies': 'login.target',
        }

    def generate(self, *, create_account: bool = False, **overrides: str) -> subprocess.CompletedProcess[str]:
        values = self.values | {key.replace('_', '-'): value for key, value in overrides.items()}
        command = [PYTHON, str(GENERATOR), '--template-dir', str(TEMPLATES),
                   '--output-dir', str(self.output)]
        for key, value in values.items():
            command += ['--' + key, value]
        if create_account:
            command += ['--create-account']
        return subprocess.run(command, capture_output=True, text=True, timeout=10)

    def read(self, name: str) -> str:
        return (self.output / name).read_text()

    def test_explicit_account_paths_pam_and_vt(self) -> None:
        result = self.generate()
        self.assertEqual(result.returncode, 0, result.stderr)
        config = tomllib.loads(self.read('noctalia-greeter.toml'))
        self.assertEqual(config['terminal']['vt'], 7)
        self.assertEqual(config['general']['service'], 'site-login')
        self.assertEqual(config['default_session']['user'], '_site-greeter')
        self.assertEqual(config['default_session']['service'], 'site-greeter')
        self.assertEqual(shlex.split(config['default_session']['command']), [self.values['session']])
        self.assertEqual(self.read('noctalia-greeter').splitlines()[0], '#!/usr/bin/openrc-run')

    def test_reuse_does_not_declare_shared_accounts(self) -> None:
        result = self.generate()
        self.assertEqual(result.returncode, 0, result.stderr)
        lines = self.read('noctalia-greeter.sysusers').splitlines()
        self.assertFalse([line for line in lines if line and not line.startswith('#')])
        state = self.read('noctalia-greeter.tmpfiles').splitlines()[-1]
        self.assertEqual(shlex.split(state), [
            'd', self.values['state-dir'].replace('%', '%%'), ':0750',
            ':_site-greeter', ':site-primary', '-', '-',
        ])

    def test_account_creation_requires_explicit_request(self) -> None:
        result = self.generate(create_account=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        declarations = [shlex.split(line) for line in self.read('noctalia-greeter.sysusers').splitlines()
                        if line and not line.startswith('#')]
        self.assertEqual(declarations, [
            ['g', 'site-primary', '-'],
            ['u', '_site-greeter', '-:site-primary', 'Noctalia greeter',
             self.values['state-dir'].replace('%', '%%'), '-'],
        ])
        self.assertEqual(self.generate().returncode, 0)
        self.assertNotIn('\nu ', self.read('noctalia-greeter.sysusers'))
        self.assertNotIn('\ng ', self.read('noctalia-greeter.sysusers'))

    def test_preserves_stock_configuration_and_does_not_install(self) -> None:
        stock = self.directory / 'etc/greetd/config.toml'
        stock.parent.mkdir(parents=True)
        stock.write_text('administrator settings\n')
        result = self.generate()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(stock.read_text(), 'administrator settings\n')
        self.assertFalse(Path(self.values['config']).exists())
        self.assertFalse(Path(self.values['state-dir']).exists())
        self.assertFalse(Path(self.values['launcher']).exists())
        self.assertFalse((self.directory / 'etc/systemd').exists())

    def test_invalid_inputs_write_nothing(self) -> None:
        for override in (
            {'user': ''}, {'user': 'root'}, {'group': 'root'},
            {'user': 'name\nu injected'}, {'pam_service': '../other'},
            {'config': 'relative.toml'}, {'state_dir': '/var/lib/../etc'},
            {'greetd': '/usr/bin/greetd\nmalicious'}, {'vt': '0'}, {'vt': '64'},
            {'openrc_run': '/path with space/openrc-run'},
            {'openrc_dependencies': 'localmount\nmalicious'},
            {'dinit_dependencies': '../other'},
        ):
            with self.subTest(override=override):
                result = self.generate(**override)
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse(self.output.exists(), result.stderr)

    def test_native_service_commands_and_script_modes(self) -> None:
        result = self.generate()
        self.assertEqual(result.returncode, 0, result.stderr)
        unit = configparser.ConfigParser(interpolation=None, strict=False)
        unit.read(self.output / 'noctalia-greeter.service')
        self.assertEqual(json.loads(unit['Service']['ExecStart']).replace('%%', '%'), self.values['launcher'])
        self.assertNotIn('User', unit['Service'])
        self.assertIn('greetd.service', unit['Unit']['Conflicts'])
        self.assertIn('getty@tty7.service', unit['Unit']['Conflicts'])
        dinit = self.read('noctalia-greeter.dinit')
        self.assertIn('command = ' + json.dumps(self.values['launcher']), dinit)
        for name in ('noctalia-greeter-start', 'noctalia-greeter.run', 'noctalia-greeter'):
            self.assertEqual((self.output / name).stat().st_mode & 0o777, 0o755)
            result = subprocess.run(['sh', '-n', str(self.output / name)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_service_manager_expansions_remain_literal(self) -> None:
        launcher = str(self.directory / 'libexec/start $literal%')
        result = self.generate(launcher=launcher, user='site.login', pam_service='site.login')
        self.assertEqual(result.returncode, 0, result.stderr)
        unit = configparser.ConfigParser(interpolation=None, strict=False)
        unit.read(self.output / 'noctalia-greeter.service')
        self.assertEqual(json.loads(unit['Service']['ExecStart']).replace('$$', '$').replace('%%', '%'), launcher)
        command = next(line.split('=', 1)[1].strip() for line in
                       self.read('noctalia-greeter.dinit').splitlines() if line.startswith('command ='))
        self.assertEqual(json.loads(command).replace('$$', '$'), launcher)

    def test_native_dependencies_are_package_inputs(self) -> None:
        result = self.generate(openrc_dependencies='localmount,site-session',
                               dinit_dependencies='site-boot,site-session')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('    need localmount site-session\n', self.read('noctalia-greeter'))
        dinit = self.read('noctalia-greeter.dinit')
        self.assertNotIn('login.target', dinit)
        self.assertIn('depends-on = site-boot\ndepends-on = site-session\n', dinit)
        result = self.generate(openrc_dependencies='', dinit_dependencies='')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn('    need ', self.read('noctalia-greeter'))
        self.assertNotIn('depends-on', self.read('noctalia-greeter.dinit'))

    def install_stub(self, field: str, event: str) -> None:
        binary = Path(self.values[field])
        binary.parent.mkdir(parents=True, exist_ok=True)
        binary.write_text(
            f'#!{PYTHON}\n'
            'import json, os, sys\n'
            'with open(os.environ["PROFILE_EVENTS"], "a") as output:\n'
            f'    output.write(json.dumps({{"event": {event!r}, "args": sys.argv[1:], '
            '"pid": os.getpid(), "config": os.environ.get("GREETD_CONFIG"), '
            '"state": os.environ.get("NOCTALIA_GREETER_STATE_DIR")}) + "\\n")\n'
            f'sys.exit(int(os.environ.get("PREPARE_EXIT", "0")) if {event!r} == "prepare" else 0)\n'
        )
        binary.chmod(0o755)

    def run_launcher(self, prepare_exit: int = 0) -> tuple[int, int, list[dict]]:
        self.install_stub('prepare', 'prepare')
        self.install_stub('greetd', 'greetd')
        result = self.generate()
        self.assertEqual(result.returncode, 0, result.stderr)
        events = self.directory / 'events.jsonl'
        process = subprocess.Popen(
            ['sh', str(self.output / 'noctalia-greeter-start')],
            env=os.environ | {'PROFILE_EVENTS': str(events), 'PREPARE_EXIT': str(prepare_exit)},
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        stdout, stderr = process.communicate(timeout=10)
        self.assertEqual(stdout, '')
        self.assertEqual(stderr, '')
        return process.returncode, process.pid, [json.loads(line) for line in events.read_text().splitlines()]

    def test_preparation_then_exec_preserves_daemon_pid_and_literal_arguments(self) -> None:
        code, pid, events = self.run_launcher()
        self.assertEqual(code, 0)
        self.assertEqual([event['event'] for event in events], ['prepare', 'greetd'])
        self.assertEqual(events[0]['args'], [
            '--greetd-config', self.values['config'], '--expected-group', 'site-primary', '--expected-vt', '7',
        ])
        self.assertEqual(events[1]['args'], ['--config', self.values['config']])
        self.assertEqual(events[1]['pid'], pid)
        for event in events:
            self.assertEqual(event['config'], self.values['config'])
            self.assertEqual(event['state'], self.values['state-dir'])

    def test_failed_preparation_does_not_start_greetd(self) -> None:
        code, _, events = self.run_launcher(37)
        self.assertEqual(code, 37)
        self.assertEqual([event['event'] for event in events], ['prepare'])


@unittest.skipUnless(MESON, 'Meson is needed for build integration checks')
class MesonProfileTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory(prefix='noctalia-profile-meson-')
        self.addCleanup(self.temporary.cleanup)
        self.directory = Path(self.temporary.name)
        self.source = self.directory / 'source'
        self.source.mkdir()
        (self.source / 'meson.build').write_text("project('deployment-test')\nsubdir('data/deployment')\n")
        shutil.copy(ROOT / 'meson_options.txt', self.source)
        shutil.copytree(TEMPLATES, self.source / 'data/deployment')
        (self.source / 'tools').mkdir()
        shutil.copy(GENERATOR, self.source / 'tools')
        self.build = self.directory / 'build'

    def command(self, *args: str, check: bool = True) -> subprocess.CompletedProcess[str]:
        return subprocess.run([MESON, *args], capture_output=True, text=True, check=check, timeout=20)

    def test_opt_in_profile_uses_meson_directories_and_installs_nothing(self) -> None:
        self.command('setup', str(self.build), str(self.source), '--prefix=/opt/noctalia test',
                     '--sysconfdir=/etc', '--libexecdir=libexec', '-Ddeployment_profile=true',
                     '-Ddeployment_user=_custom', '-Ddeployment_group=custom-primary',
                     '-Ddeployment_greetd=/usr/sbin/greetd', '-Ddeployment_vt=7',
                     '-Ddeployment_openrc_dependencies=localmount,site-session',
                     '-Ddeployment_dinit_dependencies=site-boot')
        self.command('compile', '-C', str(self.build), 'deployment-profile')
        generated = self.build / 'data/deployment'
        config = tomllib.loads((generated / 'noctalia-greeter.toml').read_text())
        self.assertEqual(config['default_session']['user'], '_custom')
        self.assertEqual(shlex.split(config['default_session']['command']),
                         ['/opt/noctalia test/bin/noctalia-greeter-session'])
        launcher = (generated / 'noctalia-greeter-start').read_text()
        self.assertIn('exec /usr/sbin/greetd --config /etc/greetd/noctalia-greeter.toml', launcher)
        self.assertIn("'/opt/noctalia test/bin/noctalia-greeter-prepare'", launcher)
        self.assertIn('need localmount site-session', (generated / 'noctalia-greeter').read_text())
        self.assertIn('depends-on = site-boot', (generated / 'noctalia-greeter.dinit').read_text())
        self.assertEqual(json.loads(self.command('introspect', str(self.build), '--installed').stdout), {})

    def test_default_is_disabled_and_enabled_profile_requires_account(self) -> None:
        self.command('setup', str(self.build), str(self.source))
        self.command('compile', '-C', str(self.build))
        self.assertFalse((self.build / 'data/deployment/noctalia-greeter.toml').exists())
        result = self.command('setup', str(self.directory / 'invalid'), str(self.source),
                              '-Ddeployment_profile=true', check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('explicit deployment_user and deployment_group', result.stdout)


if __name__ == '__main__':
    unittest.main()
