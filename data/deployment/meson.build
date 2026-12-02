_deployment_config = ''
_deployment_state = '/var/lib/noctalia-greeter'
_deployment_native = get_option('deployment_init')
_deployment_service_dir = get_option('deployment_service_dir')
if not get_option('deployment_profile') and (get_option('deployment_service_dir') != '' or get_option('deployment_tmpfiles_dir') != '')
  error('deployment installation requires deployment_profile=true')
endif
if get_option('deployment_profile')
  if get_option('deployment_user') == '' or get_option('deployment_group') == ''
    error('deployment_user and deployment_group must not be empty')
  endif
  if _deployment_native == 'systemd' and _deployment_service_dir == ''
    # Query the target's metadata, including when cross-compiling; never guess a distro path.
    _deployment_systemd = dependency('systemd', method: 'pkg-config', native: false,
      required: false, allow_fallback: false)
    if _deployment_systemd.found()
      _deployment_service_dir = _deployment_systemd.get_variable(
        pkgconfig: 'systemdsystemunitdir', default_value: '')
    endif
    if _deployment_service_dir == ''
      error('systemd deployment requires target pkg-config metadata with systemdsystemunitdir; ' +
        'install that metadata or set -Ddeployment_service_dir to the target unit directory')
    endif
  endif
  if _deployment_native != 'none' and _deployment_service_dir == ''
    error('deployment_init=' + _deployment_native + ' requires an explicit deployment_service_dir; ' +
      'for another init set deployment_init=openrc, deployment_init=runit, deployment_init=dinit or deployment_init=none')
  endif
  foreach directory, value : {
    'deployment_service_dir': _deployment_service_dir,
    'deployment_tmpfiles_dir': get_option('deployment_tmpfiles_dir'),
  }
    if value != '' and (not value.startswith('/') or '..' in value.split('/'))
      error(directory + ' must be an absolute installation directory without parent components')
    endif
  endforeach

  _deployment_config = get_option('deployment_config')
  if _deployment_config == ''
    _deployment_config = get_option('prefix') / get_option('sysconfdir') / 'greetd/noctalia-greeter.toml'
  endif
  _deployment_state = get_option('deployment_state_dir')
  _deployment_python = find_program('python3')
  _deployment_generator = files('../../tools/generate-deployment-profile.py')
  _deployment_args = [
    '--user', get_option('deployment_user'),
    '--group', get_option('deployment_group'),
    '--greetd', get_option('deployment_greetd'),
    '--session', get_option('prefix') / get_option('bindir') / 'noctalia-greeter-session',
    '--prepare', get_option('prefix') / get_option('bindir') / 'noctalia-greeter-prepare',
    '--launcher', get_option('prefix') / get_option('libexecdir') / 'noctalia-greeter-start',
    '--config', _deployment_config,
    '--state-dir', _deployment_state,
    '--vt', get_option('deployment_vt').to_string(),
    '--pam-service', get_option('deployment_pam_service'),
    '--greeter-pam-service', get_option('deployment_greeter_pam_service'),
    '--logger', get_option('deployment_logger'),
    '--runit-sv', get_option('deployment_runit_sv'),
    '--systemd-dependencies', ','.join(get_option('deployment_systemd_dependencies')),
    '--openrc-run', get_option('deployment_openrc_run'),
    '--openrc-dependencies', ','.join(get_option('deployment_openrc_dependencies')),
    '--dinit-dependencies', ','.join(get_option('deployment_dinit_dependencies')),
  ]
  foreach directory : get_option('deployment_pam_dirs')
    _deployment_args += ['--pam-dir', directory]
  endforeach
  foreach dependency : get_option('deployment_runit_dependencies')
    _deployment_args += ['--runit-dependency', dependency]
  endforeach

  _deployment_templates = {
    'greetd.toml.in': 'noctalia-greeter.toml',
    'tmpfiles.conf.in': 'noctalia-greeter.tmpfiles',
    'start.in': 'noctalia-greeter-start',
    'systemd.service.in': 'noctalia-greeter.service',
    'openrc.in': 'noctalia-greeter',
    'runit.run.in': 'noctalia-greeter.run',
    'runit.finish.in': 'noctalia-greeter.finish',
    'runit.log.in': 'noctalia-greeter.log',
    'dinit.in': 'noctalia-greeter.dinit',
  }
  _deployment_outputs = {}
  foreach template, output : _deployment_templates
    _deployment_outputs += {output: configure_file(
      input: template, output: output,
      command: [_deployment_python, _deployment_generator,
        '--template-dir', meson.current_source_dir(), '--output-dir', meson.current_build_dir(),
        '--template', template] + _deployment_args,
    )}
  endforeach
  run_target('deployment-profile',
    command: [_deployment_python, _deployment_generator,
      '--template-dir', meson.current_source_dir(), '--output-dir', meson.current_build_dir()] + _deployment_args,
  )

  if _deployment_native != 'none'
    # Config is installed only when missing, including on direct Meson reinstalls.
    meson.add_install_script(_deployment_python, files('../../tools/install-deployment-config.py'),
      meson.current_build_dir() / 'noctalia-greeter.toml', _deployment_config)
    install_data(_deployment_outputs['noctalia-greeter-start'],
      install_dir: get_option('libexecdir'), install_mode: 'rwxr-xr-x')
    service_dir = _deployment_service_dir
    if _deployment_native == 'systemd'
      install_data(_deployment_outputs['noctalia-greeter.service'], install_dir: service_dir)
    elif _deployment_native == 'openrc'
      install_data(_deployment_outputs['noctalia-greeter'], install_dir: service_dir, install_mode: 'rwxr-xr-x')
    elif _deployment_native == 'runit'
      install_data(_deployment_outputs['noctalia-greeter.run'], install_dir: service_dir / 'noctalia-greeter',
        rename: 'run', install_mode: 'rwxr-xr-x')
      install_data(_deployment_outputs['noctalia-greeter.finish'], install_dir: service_dir / 'noctalia-greeter',
        rename: 'finish', install_mode: 'rwxr-xr-x')
      install_data(_deployment_outputs['noctalia-greeter.log'], install_dir: service_dir / 'noctalia-greeter/log',
        rename: 'run', install_mode: 'rwxr-xr-x')
    elif _deployment_native == 'dinit'
      install_data(_deployment_outputs['noctalia-greeter.dinit'], install_dir: service_dir, rename: 'noctalia-greeter')
    endif
  endif
  if get_option('deployment_tmpfiles_dir') != ''
    install_data(_deployment_outputs['noctalia-greeter.tmpfiles'], install_dir: get_option('deployment_tmpfiles_dir'),
      rename: 'noctalia-greeter.conf')
  endif
  summary({
    'Init adapter (change for non-systemd targets)': _deployment_native,
    'Service directory': _deployment_service_dir,
  }, section: 'Managed deployment')
endif
