project('kyf31-camera', 'c', version: '0.1.0', license: 'GPL-3.0-or-later', default_options: ['buildtype=debugoptimized', 'c_std=gnu11', 'warning_level=2', 'werror=true'])
deps = [dependency('bananui2'), dependency('gio-unix-2.0'), dependency('pangocairo')]
add_project_arguments('-Wno-unused-parameter', language: 'c')
executable('kyf31-camera', ['src/main.c', 'src/ppm.c'], dependencies: deps, install: true)
test('ppm', executable('test-ppm', ['tests/test-ppm.c', 'src/ppm.c'], dependencies: [dependency('glib-2.0'), dependency('cairo')]))
