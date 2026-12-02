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
PKG_CONFIG = shutil.which('pkg-config')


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

    def generate(self, *extra_args: str, **overrides: str) -> subprocess.CompletedProcess[str]:
        values = self.values | {key.replace('_', '-'): value for key, value in overrides.items()}
        command = [PYTHON, str(GENERATOR), '--template-dir', str(TEMPLATES),
                   '--output-dir', str(self.output)]
        for key, value in values.items():
            command += ['--' + key, value]
        command += extra_args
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

    def test_state_rule_uses_existing_account_without_account_declarations(self) -> None:
        result = self.generate()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse((self.output / 'noctalia-greeter.sysusers').exists())
        state = self.read('noctalia-greeter.tmpfiles').splitlines()[-1]
        self.assertEqual(shlex.split(state), [
            'd', self.values['state-dir'].replace('%', '%%'), ':0750',
            ':_site-greeter', ':site-primary', '-', '-',
        ])

    def test_account_creation_is_not_supported(self) -> None:
        result = self.generate('--create-account')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('unrecognized arguments: --create-account', result.stderr)
        self.assertFalse(self.output.exists())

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
        command = [item.replace('$$', '$').replace('%%', '%')
                   for item in shlex.split(unit['Service']['ExecStart'])]
        self.assertEqual(command, [self.values['greetd'], '--config', self.values['config']])
        self.assertEqual(shlex.split(unit['Service']['ExecStartPre']),
                         [self.values['launcher'], '--prepare-only'])
        environment = dict(item.replace('%%', '%').split('=', 1)
                           for item in shlex.split(unit['Service']['Environment']))
        self.assertEqual(environment, {'GREETD_CONFIG': self.values['config'],
                                      'NOCTALIA_GREETER_STATE_DIR': self.values['state-dir']})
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
        daemon = str(self.directory / 'bin/greetd $literal%')
        result = self.generate(launcher=launcher, greetd=daemon, user='site.login', pam_service='site.login')
        self.assertEqual(result.returncode, 0, result.stderr)
        unit = configparser.ConfigParser(interpolation=None, strict=False)
        unit.read(self.output / 'noctalia-greeter.service')
        command = [item.replace('$$', '$').replace('%%', '%')
                   for item in shlex.split(unit['Service']['ExecStart'])]
        self.assertEqual(command, [daemon, '--config', self.values['config']])
        preflight = [item.replace('$$', '$').replace('%%', '%')
                     for item in shlex.split(unit['Service']['ExecStartPre'])]
        self.assertEqual(preflight, [launcher, '--prepare-only'])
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
            '"user": os.environ.get("GREETER_USER"), '
            '"state": os.environ.get("NOCTALIA_GREETER_STATE_DIR")}) + "\\n")\n'
            f'sys.exit(int(os.environ.get("PREPARE_EXIT", "0")) if {event!r} == "prepare" else 0)\n'
        )
        binary.chmod(0o755)

    def run_launcher(self, prepare_exit: int = 0, prepare_only: bool = False) -> tuple[int, int, list[dict]]:
        self.install_stub('prepare', 'prepare')
        self.install_stub('greetd', 'greetd')
        result = self.generate()
        self.assertEqual(result.returncode, 0, result.stderr)
        events = self.directory / 'events.jsonl'
        process = subprocess.Popen(
            ['sh', str(self.output / 'noctalia-greeter-start')] + (['--prepare-only'] if prepare_only else []),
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

    def test_prepare_only_never_starts_greetd(self) -> None:
        code, _, events = self.run_launcher(prepare_only=True)
        self.assertEqual(code, 0)
        self.assertEqual([event['event'] for event in events], ['prepare'])

    def test_legacy_state_hook_uses_the_same_ensure_only_helper(self) -> None:
        if not shutil.which('bash'):
            self.skipTest('the advanced source-install helper requires Bash')
        self.install_stub('prepare', 'prepare')
        events = self.directory / 'hook-events.jsonl'
        state = Path(self.values['state-dir'])
        state.mkdir(mode=0o700)
        before = state.stat()
        result = subprocess.run(['bash', '-c', 'source "$1"; ensure_greeter_paths "$2"',
                                 'sh', str(ROOT / 'scripts/greetd_setup_lib.sh'), '_site-greeter'],
                                env=os.environ | {'PROFILE_EVENTS': str(events),
                                    'NOCTALIA_GREETER_APPLY_APPEARANCE': self.values['prepare'],
                                    'NOCTALIA_GREETER_STATE_DIR': str(state)}, capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        event = json.loads(events.read_text())
        self.assertEqual(event['args'], ['--setup-system'])
        self.assertEqual(event['user'], '_site-greeter')
        after = state.stat()
        self.assertEqual((before.st_uid, before.st_gid, before.st_mode, before.st_ctime_ns),
                         (after.st_uid, after.st_gid, after.st_mode, after.st_ctime_ns))

    def test_installed_source_helpers_prefer_their_own_prefix(self) -> None:
        if not shutil.which('bash'):
            self.skipTest('the advanced source-install helper requires Bash')
        prefix = self.directory / 'custom-prefix'
        library = prefix / 'share/noctalia-greeter/greetd_setup_lib.sh'
        library.parent.mkdir(parents=True)
        shutil.copy(ROOT / 'scripts/greetd_setup_lib.sh', library)
        for name in ('noctalia-greeter-session', 'noctalia-greeter-apply-appearance'):
            binary = prefix / 'bin' / name
            binary.parent.mkdir(exist_ok=True)
            binary.write_text('#!/bin/sh\nexit 0\n')
            binary.chmod(0o755)
        environment = dict(os.environ)
        for variable in ('NOCTALIA_GREETER_SESSION_BIN', 'NOCTALIA_GREETER_APPLY_APPEARANCE'):
            environment.pop(variable, None)
        result = subprocess.run(['bash', '-c', 'source "$1"; find_session_bin; find_apply_appearance',
                                 'sh', str(library)], env=environment, capture_output=True, text=True, check=True)
        self.assertEqual([Path(value).resolve() for value in result.stdout.splitlines()],
                         [prefix / 'bin/noctalia-greeter-session', prefix / 'bin/noctalia-greeter-apply-appearance'])

    def test_source_setup_instructions_require_an_existing_account(self) -> None:
        if not shutil.which('bash'):
            self.skipTest('the advanced source-install helper requires Bash')
        result = subprocess.run(
            ['bash', '-c', 'source "$1"; greetd_service_command() { :; }; print_greetd_config_commands "$2" "$3"',
             'sh', str(ROOT / 'scripts/greetd_setup_lib.sh'), '/usr/bin/noctalia-greeter-session', '_site-greeter'],
            capture_output=True, text=True, check=True,
        )
        self.assertIn("account '_site-greeter' must already be supplied", result.stdout)
        self.assertIn('user = "_site-greeter"', result.stdout)
        self.assertNotRegex(result.stdout, r'\b(useradd|adduser|groupadd|addgroup)\b')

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
        shutil.copy(ROOT / 'tools/install-deployment-config.py', self.source / 'tools')
        self.build = self.directory / 'build'
        self.pkgconfig = self.directory / 'pkgconfig'
        self.pkgconfig.mkdir()
        # Isolate all metadata searches from the real host, including missing-metadata cases.
        self.environment = os.environ | {
            'PKG_CONFIG_PATH': '', 'PKG_CONFIG_LIBDIR': str(self.pkgconfig), 'PKG_CONFIG_SYSROOT_DIR': '',
        }
        if PKG_CONFIG:
            self.environment['PKG_CONFIG'] = PKG_CONFIG
        for name in ('PKG_CONFIG_FOR_BUILD', 'PKG_CONFIG_PATH_FOR_BUILD'):
            self.environment.pop(name, None)

    def write_systemd_metadata(self, unit_dir: str | None, directory: Path | None = None) -> None:
        directory = directory or self.pkgconfig
        directory.mkdir(parents=True, exist_ok=True)
        variable = 'systemdsystemunitdir=' + unit_dir + '\n' if unit_dir is not None else ''
        (directory / 'systemd.pc').write_text(
            variable + 'Name: systemd\nDescription: Test unit-directory metadata\nVersion: 1\n'
        )

    def command(self, *args: str, check: bool = True) -> subprocess.CompletedProcess[str]:
        return subprocess.run([MESON, *args], env=self.environment,
                              capture_output=True, text=True, check=check, timeout=20)

    def test_opt_in_profile_uses_meson_directories_and_installs_nothing(self) -> None:
        self.command('setup', str(self.build), str(self.source), '--prefix=/opt/noctalia test',
                     '--sysconfdir=/etc', '--libexecdir=libexec', '-Ddeployment_profile=true',
                     '-Ddeployment_init=none',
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

    @unittest.skipUnless(PKG_CONFIG, 'pkg-config is needed for systemd metadata checks')
    def test_profile_is_opt_in_and_native_install_defaults_to_systemd_and_greeter(self) -> None:
        self.write_systemd_metadata('/usr/lib/systemd/system')
        self.command('setup', str(self.build), str(self.source))
        self.command('compile', '-C', str(self.build))
        self.assertFalse((self.build / 'data/deployment/noctalia-greeter.toml').exists())
        self.assertEqual(json.loads(self.command('introspect', str(self.build), '--installed').stdout), {})
        build = self.directory / 'native-defaults'
        self.command('setup', str(build), str(self.source), '--prefix=/usr',
                     '--sysconfdir=/etc', '--libexecdir=libexec', '-Ddeployment_profile=true')
        stage = self.directory / 'stage'
        self.command('install', '-C', str(build), '--destdir', str(stage), '--no-rebuild')
        config = tomllib.loads((stage / 'etc/greetd/noctalia-greeter.toml').read_text())
        self.assertEqual(config['default_session']['user'], 'greeter')
        self.assertIn('--expected-group greeter', (stage / 'usr/libexec/noctalia-greeter-start').read_text())
        self.assertTrue((stage / 'usr/lib/systemd/system/noctalia-greeter.service').is_file())
        generated = build / 'data/deployment'
        self.assertIn(':greeter :greeter', (generated / 'noctalia-greeter.tmpfiles').read_text())
        self.assertFalse((generated / 'noctalia-greeter.sysusers').exists())
        self.assertFalse((stage / 'usr/lib/sysusers.d').exists())
        self.assertFalse((stage / 'var').exists())
        self.assertFalse((stage / 'etc/passwd').exists())

    def test_native_installations_preserve_config_and_remain_disabled(self) -> None:
        # Explicit paths must win even when metadata declares a different directory.
        self.write_systemd_metadata('/metadata/systemd/system')
        for native, service_name in (
            ('systemd', 'noctalia-greeter.service'), ('openrc', 'noctalia-greeter'),
            ('runit', 'noctalia-greeter/run'), ('dinit', 'noctalia-greeter'),
        ):
            with self.subTest(init=native):
                build = self.directory / ('build-' + native)
                stage = self.directory / ('stage-' + native)
                service_dir = '/site services/' + native
                self.command('setup', str(build), str(self.source), '--prefix=/opt/noctalia test',
                             '--sysconfdir=/etc', '--libexecdir=libexec', '-Ddeployment_profile=true',
                             '-Ddeployment_user=_site', '-Ddeployment_group=actual-primary',
                             '-Ddeployment_init=' + native, '-Ddeployment_service_dir=' + service_dir,
                             '-Ddeployment_pam_dirs=/etc/site-pam,/usr/lib/site-pam',
                             '-Ddeployment_runit_dependencies=/active services/dbus,/active services/session',
                             '-Ddeployment_systemd_dependencies=site-bus.service,site-seat.service')
                self.command('install', '-C', str(build), '--destdir', str(stage), '--no-rebuild')
                service = stage / service_dir.lstrip('/') / service_name
                self.assertTrue(service.is_file())
                self.assertEqual(service.stat().st_mode & 0o777, 0o755 if native in ('openrc', 'runit') else 0o644)
                launcher = stage / 'opt/noctalia test/libexec/noctalia-greeter-start'
                self.assertTrue(launcher.is_file())
                self.assertIn('--pam-dir /etc/site-pam --pam-dir /usr/lib/site-pam', launcher.read_text())
                config = stage / 'etc/greetd/noctalia-greeter.toml'
                self.assertEqual(tomllib.loads(config.read_text())['default_session']['user'], '_site')
                if native == 'runit':
                    self.assertTrue((service.parent / 'finish').is_file())
                    self.assertTrue((service.parent / 'log/run').is_file())
                    self.assertIn("'/active services/dbus'", service.read_text())
                # Installation performs no account/state provisioning or activation.
                self.assertFalse((stage / 'var').exists())
                self.assertFalse((stage / 'etc/passwd').exists())
                self.assertFalse((stage / 'etc/greetd/config.toml').exists())
                self.assertFalse(any(path.is_symlink() for path in stage.rglob('*')))
                config.write_text('administrator settings\n')
                config.chmod(0o444)
                before = config.stat()
                self.command('install', '-C', str(build), '--destdir', str(stage), '--no-rebuild')
                after = config.stat()
                self.assertEqual(config.read_text(), 'administrator settings\n')
                self.assertEqual((before.st_ino, before.st_mode, before.st_mtime_ns, before.st_ctime_ns),
                                 (after.st_ino, after.st_mode, after.st_mtime_ns, after.st_ctime_ns))
                config.unlink()
                config.symlink_to('declarative.toml')
                self.command('install', '-C', str(build), '--destdir', str(stage), '--no-rebuild')
                self.assertTrue(config.is_symlink())
                self.assertEqual(os.readlink(config), 'declarative.toml')
                self.assertFalse((config.parent / 'declarative.toml').exists())

    def test_optional_state_rule_matches_existing_account(self) -> None:
        self.command('setup', str(self.build), str(self.source), '-Ddeployment_profile=true',
                     '-Ddeployment_init=none',
                     '-Ddeployment_user=_site', '-Ddeployment_group=actual-primary',
                     '-Ddeployment_tmpfiles_dir=/usr/lib/tmpfiles.d')
        stage = self.directory / 'stage'
        self.command('install', '-C', str(self.build), '--destdir', str(stage), '--no-rebuild')
        self.assertFalse((stage / 'usr/lib/sysusers.d').exists())
        self.assertIn(':_site :actual-primary', (stage / 'usr/lib/tmpfiles.d/noctalia-greeter.conf').read_text())
        self.assertFalse((stage / 'etc/greetd/noctalia-greeter.toml').exists())

    def test_invalid_installation_inputs_are_rejected(self) -> None:
        self.write_systemd_metadata('/metadata/systemd/system')
        for number, arguments in enumerate((
            ['-Ddeployment_init=systemd', '-Ddeployment_service_dir=/site'],
            ['-Ddeployment_profile=true', '-Ddeployment_user='],
            ['-Ddeployment_profile=true', '-Ddeployment_group='],
            ['-Ddeployment_profile=true', '-Ddeployment_user=_site', '-Ddeployment_group=primary', '-Ddeployment_init=runit'],
            ['-Ddeployment_profile=true', '-Ddeployment_init=openrc'],
            ['-Ddeployment_profile=true', '-Ddeployment_init=dinit'],
            ['-Ddeployment_profile=true', '-Ddeployment_init=none', '-Ddeployment_tmpfiles_dir=relative'],
            ['-Ddeployment_profile=true', '-Ddeployment_init=none', '-Ddeployment_sysusers_dir=/usr/lib/sysusers.d'],
            ['-Ddeployment_profile=true', '-Ddeployment_init=none', '-Ddeployment_create_account=true'],
        )):
            with self.subTest(arguments=arguments):
                result = self.command('setup', str(self.directory / ('invalid-' + str(number))),
                                      str(self.source), *arguments, check=False)
                self.assertNotEqual(result.returncode, 0)
                if any(argument in ('-Ddeployment_init=openrc', '-Ddeployment_init=runit', '-Ddeployment_init=dinit') for argument in arguments):
                    self.assertIn('requires an explicit deployment_service_dir', result.stdout)
                if any(argument.startswith(('-Ddeployment_sysusers_dir=', '-Ddeployment_create_account=')) for argument in arguments):
                    self.assertIn('Unknown option', result.stdout)

    @unittest.skipUnless(PKG_CONFIG, 'pkg-config is needed for systemd metadata checks')
    def test_systemd_metadata_must_supply_an_absolute_unit_directory(self) -> None:
        for number, (kind, directory) in enumerate((
            ('missing-package', None), ('missing-variable', None), ('empty-variable', ''),
            ('relative-path', 'lib/systemd/system'), ('parent-path', '/usr/lib/../systemd/system'),
            ('missing-program', '/metadata/systemd/system'),
        )):
            with self.subTest(metadata=kind):
                if kind != 'missing-package':
                    self.write_systemd_metadata(directory)
                if kind == 'missing-program':
                    self.environment['PKG_CONFIG'] = str(self.directory / 'absent-pkg-config')
                result = self.command('setup', str(self.directory / ('metadata-' + str(number))),
                                      str(self.source), '-Ddeployment_profile=true', check=False)
                self.assertNotEqual(result.returncode, 0)
                if kind in ('missing-package', 'missing-variable', 'empty-variable', 'missing-program'):
                    self.assertIn('systemdsystemunitdir', result.stdout)
                    self.assertIn('-Ddeployment_service_dir', result.stdout)
                else:
                    self.assertIn('deployment_service_dir must be an absolute installation directory', result.stdout)
        # A supplied directory must remain usable without pkg-config itself.
        self.command('setup', str(self.directory / 'override-without-pkg-config'), str(self.source),
                     '-Ddeployment_profile=true', '-Ddeployment_service_dir=/explicit/systemd/system')

    @unittest.skipUnless(PKG_CONFIG, 'pkg-config is needed for cross-build metadata checks')
    def test_cross_build_uses_only_target_systemd_metadata(self) -> None:
        build_metadata = self.directory / 'build-pkgconfig'
        target_metadata = self.directory / 'target-pkgconfig'
        self.write_systemd_metadata('/build-machine/systemd/system', build_metadata)
        self.write_systemd_metadata('/target vendor/systemd/system', target_metadata)
        native = self.directory / 'native.ini'
        native.write_text(
            f'[binaries]\npkg-config = {PKG_CONFIG!r}\n'
            f'[built-in options]\npkg_config_path = [{str(build_metadata)!r}]\n'
        )
        cross = self.directory / 'cross.ini'
        cross.write_text(
            f'[binaries]\npkg-config = {PKG_CONFIG!r}\n'
            f'[properties]\npkg_config_libdir = [{str(target_metadata)!r}]\n'
            "[host_machine]\nsystem = 'linux'\ncpu_family = 'aarch64'\ncpu = 'armv8'\nendian = 'little'\n"
        )
        self.command('setup', str(self.build), str(self.source), '-Ddeployment_profile=true',
                     '--native-file', str(native), '--cross-file', str(cross))
        stage = self.directory / 'stage'
        self.command('install', '-C', str(self.build), '--destdir', str(stage), '--no-rebuild')
        self.assertTrue((stage / 'target vendor/systemd/system/noctalia-greeter.service').is_file())
        self.assertFalse((stage / 'build-machine').exists())
        (target_metadata / 'systemd.pc').unlink()
        result = self.command('setup', str(self.directory / 'missing-target-build'), str(self.source),
                              '-Ddeployment_profile=true', '--native-file', str(native),
                              '--cross-file', str(cross), check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('systemd deployment requires target pkg-config metadata', result.stdout)


if __name__ == '__main__':
    unittest.main()
