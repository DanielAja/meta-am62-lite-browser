project('am62-osk', 'c',
  version: '1.0.0',
  license: 'MIT',
  default_options: [
    'c_std=c11',
    'optimization=3',
    'warning_level=2',
    'b_lto=true',
  ]
)

cc = meson.get_compiler('c')
m_dep = cc.find_library('m', required: false)
freetype_dep = dependency('freetype2', required: false)

extra_cflags = ['-D_POSIX_C_SOURCE=200809L']
extra_ldflags = []
if host_machine.cpu_family() == 'aarch64'
  if cc.has_argument('-mcpu=cortex-a53+crc')
    extra_cflags += ['-mcpu=cortex-a53+crc']
  endif
  if cc.has_argument('-mfix-cortex-a53-835769')
    extra_cflags += ['-mfix-cortex-a53-835769']
  endif
  if cc.has_link_argument('-mfix-cortex-a53-843419')
    extra_ldflags += ['-mfix-cortex-a53-843419']
  endif
endif

core_deps = [m_dep]
if freetype_dep.found()
  extra_cflags += ['-DHAVE_FREETYPE=1']
  core_deps += [freetype_dep]
endif

inc = include_directories('include')

libam62_osk_core = static_library('am62_osk_core',
  [
    'src/am62_osk_layout.c',
    'src/am62_osk_render.c',
  ],
  include_directories: inc,
  c_args: extra_cflags,
  dependencies: core_deps,
)

if host_machine.system() == 'linux'
  wayland_client = dependency('wayland-client')
  wayland_protocols = dependency('wayland-protocols')
  wayland_scanner = find_program('wayland-scanner', native: true)

  wl_proto_dir = wayland_protocols.get_variable('pkgdatadir')
  local_proto_dir = meson.current_source_dir() / 'protocols'

  proto_specs = [
    ['xdg-shell', wl_proto_dir / 'stable/xdg-shell/xdg-shell.xml'],
    ['wlr-layer-shell-unstable-v1', local_proto_dir / 'wlr-layer-shell-unstable-v1.xml'],
    ['input-method-unstable-v2', local_proto_dir / 'input-method-unstable-v2.xml'],
    ['virtual-keyboard-unstable-v1', local_proto_dir / 'virtual-keyboard-unstable-v1.xml'],
  ]

  proto_sources = []
  foreach spec : proto_specs
    name = spec[0]
    xml = spec[1]
    proto_sources += custom_target(name + '-client-header',
      input: xml,
      output: name + '-client-protocol.h',
      command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
    )
    proto_sources += custom_target(name + '-protocol-code',
      input: xml,
      output: name + '-protocol.c',
      command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
    )
  endforeach

  osk_exe = executable('am62-osk',
    [
      'src/am62_osk_main.c',
      'src/am62_osk_wayland.c',
    ] + proto_sources,
    include_directories: [inc, include_directories('src')],
    c_args: extra_cflags + ['-DHAVE_WAYLAND=1', '-D_GNU_SOURCE'],
    link_args: extra_ldflags,
    link_with: libam62_osk_core,
    dependencies: core_deps + [wayland_client],
    install: true,
  )

  test('am62-osk-self-test', osk_exe, args: ['--self-test'])
else
  preview_exe = executable('am62-osk-preview',
    [
      'src/am62_osk_main.c',
    ],
    include_directories: [inc, include_directories('src')],
    c_args: extra_cflags,
    link_args: extra_ldflags,
    link_with: libam62_osk_core,
    dependencies: core_deps,
    install: false,
  )

  test('am62-osk-self-test', preview_exe, args: ['--self-test'])
endif
