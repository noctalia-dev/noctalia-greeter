if get_option('deployment_profile')
  if get_option('deployment_user') == '' or get_option('deployment_group') == ''
    error('deployment_profile requires explicit deployment_user and deployment_group')
  endif

  _deployment_config = get_option('deployment_config')
  if _deployment_config == ''
    _deployment_config = get_option('prefix') / get_option('sysconfdir') / 'greetd/noctalia-greeter.toml'
  endif
  _deployment_args = [
    '--user', get_option('deployment_user'),
    '--group', get_option('deployment_group'),
    '--greetd', get_option('deployment_greetd'),
    '--session', get_option('prefix') / get_option('bindir') / 'noctalia-greeter-session',
    '--prepare', get_option('prefix') / get_option('bindir') / 'noctalia-greeter-prepare',
    '--launcher', get_option('prefix') / get_option('libexecdir') / 'noctalia-greeter-start',
    '--config', _deployment_config,
    '--state-dir', get_option('deployment_state_dir'),
    '--vt', get_option('deployment_vt').to_string(),
    '--pam-service', get_option('deployment_pam_service'),
    '--greeter-pam-service', get_option('deployment_greeter_pam_service'),
    '--openrc-run', get_option('deployment_openrc_run'),
    '--openrc-dependencies', ','.join(get_option('deployment_openrc_dependencies')),
    '--dinit-dependencies', ','.join(get_option('deployment_dinit_dependencies')),
  ]
  if get_option('deployment_create_account')
    _deployment_args += '--create-account'
  endif

  custom_target(
    'deployment-profile',
    input: files(
      'greetd.toml.in', 'sysusers.conf.in', 'tmpfiles.conf.in', 'start.in',
      'systemd.service.in', 'openrc.in', 'runit.run.in', 'dinit.in',
    ),
    output: [
      'noctalia-greeter.toml', 'noctalia-greeter.sysusers', 'noctalia-greeter.tmpfiles',
      'noctalia-greeter-start', 'noctalia-greeter.service', 'noctalia-greeter',
      'noctalia-greeter.run', 'noctalia-greeter.dinit',
    ],
    command: [
      find_program('python3'), meson.project_source_root() / 'tools/generate-deployment-profile.py',
      '--template-dir', meson.current_source_dir(), '--output-dir', '@OUTDIR@',
    ] + _deployment_args,
    depend_files: files('../../tools/generate-deployment-profile.py'),
    build_by_default: true,
    install: false,
  )
endif
