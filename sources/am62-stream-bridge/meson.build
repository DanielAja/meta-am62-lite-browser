project('am62-stream-bridge', 'c',
  version: '1.1.0',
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
threads_dep = dependency('threads')
avcodec_dep = dependency('libavcodec', required: false)
avutil_dep = dependency('libavutil', required: false)

extra_cflags = []
extra_link_args = []
core_deps = [m_dep]

if avcodec_dep.found() and avutil_dep.found()
  extra_cflags += ['-DHAVE_LIBAVCODEC']
  core_deps += [avcodec_dep, avutil_dep]
endif

if host_machine.cpu_family() == 'aarch64'
  # Cortex-A53 tuned codegen (avoid +crypto: not present on all AM62x SKUs)
  if cc.has_argument('-mcpu=cortex-a53+crc')
    extra_cflags += ['-mcpu=cortex-a53+crc']
  endif
  if cc.has_argument('-mfix-cortex-a53-835769')
    extra_cflags += ['-mfix-cortex-a53-835769']
  endif
  # Erratum 843419 is a link-time ADRP veneer fix and must be passed to the linker
  if cc.has_link_argument('-mfix-cortex-a53-843419')
    extra_link_args += ['-mfix-cortex-a53-843419']
  endif
endif

inc = include_directories('include')

libam62_core = static_library('am62_core',
  [
    'src/am62_gf256.c',
    'src/am62_sw_rlnc.c',
    'src/am62_congestion.c',
    'src/am62_nv12_pack.c',
    'src/am62_dmabuf_pool.c',
    'src/am62_h264_decoder.c',
    'src/am62_raw_transport.c',
  ],
  include_directories: inc,
  c_args: extra_cflags,
  dependencies: core_deps,
)

executable('am64-ppd-shaper',
  'src/am64_ppd_shaper.c',
  include_directories: inc,
  c_args: extra_cflags,
  link_args: extra_link_args,
  link_with: libam62_core,
  dependencies: core_deps,
  install: true,
)

executable('am62-rx-bridge',
  'src/am62_rx_bridge.c',
  include_directories: inc,
  c_args: extra_cflags,
  link_args: extra_link_args,
  link_with: libam62_core,
  dependencies: core_deps + [threads_dep],
  install: true,
)

test_exe = executable('test-am62-core',
  'tests/test_am62_core.c',
  include_directories: inc,
  c_args: extra_cflags,
  link_args: extra_link_args,
  link_with: libam62_core,
  dependencies: core_deps + [threads_dep],
)

test('am62-core-unit-and-bench', test_exe)
