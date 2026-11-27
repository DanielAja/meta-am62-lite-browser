project('am64-r5f-pacer', 'c',
  version: '1.0.0',
  license: 'MIT',
  default_options: [
    'c_std=c11',
    'optimization=3',
    'warning_level=2',
  ]
)

cc = meson.get_compiler('c')
threads_dep = dependency('threads', required: false)

extra_cflags = []
if host_machine.cpu_family() == 'arm'
  # Bare-metal Cortex-R5F flags (no floating-point required by pacer core)
  if cc.has_argument('-mcpu=cortex-r5')
    extra_cflags += ['-mcpu=cortex-r5']
  endif
elif host_machine.cpu_family() == 'aarch64'
  if cc.has_argument('-mcpu=cortex-a53+crc')
    extra_cflags += ['-mcpu=cortex-a53+crc']
  endif
endif

inc = include_directories('include')

install_headers(
  'include/am64_r5f_ipc.h',
  'include/am64_r5f_pacer.h',
  subdir: 'am64-r5f-pacer',
)

libam64_r5f_pacer = static_library('am64_r5f_pacer',
  [
    'src/am64_r5f_pacer.c',
  ],
  include_directories: inc,
  c_args: extra_cflags,
  install: true,
)

# Host simulation & benchmark harness (builds cleanly on Linux/macOS)
if not meson.is_cross_build() and threads_dep.found()
  test_r5f_pacer = executable('test-r5f-pacer',
    'tests/test_r5f_pacer.c',
    include_directories: inc,
    c_args: extra_cflags,
    link_with: libam64_r5f_pacer,
    dependencies: [threads_dep],
  )
  test('am64-r5f-pacer-sim-and-bench', test_r5f_pacer)
endif
