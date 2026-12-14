project(
  'am62-wan-proxy',
  'c',
  version: '1.0.0',
  license: 'MIT',
  default_options: [
    'c_std=c11',
    'optimization=3',
    'warning_level=2',
    'werror=true',
    'b_lto=true',
  ],
)

cc = meson.get_compiler('c')
host_cpu = host_machine.cpu_family()
host_sys = host_machine.system()

c_args = [
  '-D_POSIX_C_SOURCE=200809L',
]
link_args = []

if host_cpu == 'aarch64' and host_sys == 'linux'
  c_args += [
    '-mcpu=cortex-a53+crc',
    '-mfix-cortex-a53-835769',
  ]
  link_args += [
    '-mfix-cortex-a53-843419',
  ]
elif host_cpu == 'aarch64' and host_sys == 'darwin'
  if cc.has_argument('-march=armv8-a+crc')
    c_args += ['-march=armv8-a+crc']
  endif
endif

zstd_dep = dependency('libzstd', required: false)
deps = []
if zstd_dep.found()
  deps += [zstd_dep]
  c_args += ['-DHAVE_ZSTD=1']
endif

inc = include_directories('include')

core_lib = static_library(
  'am62_wan_core',
  files(
    'src/am62_fastcdc.c',
    'src/am62_tile_delta.c',
    'src/am62_wan_mux.c',
  ),
  include_directories: inc,
  c_args: c_args,
  dependencies: deps,
)

edge_proxy = executable(
  'am62-edge-proxy',
  files('src/am62_edge_proxy.c'),
  include_directories: inc,
  link_with: core_lib,
  c_args: c_args,
  link_args: link_args,
  dependencies: deps,
  install: true,
)

wan_proxy = executable(
  'am64-wan-proxy',
  files('src/am64_wan_proxy.c'),
  include_directories: inc,
  link_with: core_lib,
  c_args: c_args,
  link_args: link_args,
  dependencies: deps,
  install: true,
)

test_exe = executable(
  'test-wan-proxy',
  files('tests/test_wan_proxy.c'),
  include_directories: inc,
  link_with: core_lib,
  c_args: c_args,
  link_args: link_args,
  dependencies: deps,
  install: false,
)

test('am62-wan-proxy-tests', test_exe)
