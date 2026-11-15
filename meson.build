project('kyf31-tv', 'c', version: '0.1.0', license: 'GPL-3.0-or-later', default_options: ['buildtype=debugoptimized', 'c_std=gnu11', 'warning_level=2', 'werror=true'])
add_project_arguments('-Wno-unused-parameter', language: 'c')
deps = [
  dependency('bananui2'), dependency('gio-unix-2.0'), dependency('pangocairo'),
  dependency('libavformat'), dependency('libavcodec'), dependency('libavutil'),
  dependency('libswscale'), dependency('libswresample'), dependency('alsa'),
  dependency('threads'),
]
executable('kyf31-tv', ['src/main.c', 'src/channels.c', 'src/player.c'], dependencies: deps, install: true)
test('channels', executable('test-channels', ['tests/test-channels.c', 'src/channels.c'], dependencies: [dependency('glib-2.0')]))
