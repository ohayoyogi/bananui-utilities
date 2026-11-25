deps = [
  dependency('bananui2'), dependency('gio-unix-2.0'), dependency('pangocairo'),
  dependency('libavformat', required: get_option('tv')), dependency('libavcodec', required: get_option('tv')), dependency('libavutil', required: get_option('tv')),
  dependency('libswscale', required: get_option('tv')), dependency('libswresample', required: get_option('tv')), dependency('alsa', required: get_option('tv')),
  dependency('threads'),
]
if deps[3].found() and deps[4].found() and deps[5].found() and deps[6].found() and deps[7].found() and deps[8].found()
executable('bananui-tv', ['src/main.c', 'src/channels.c', 'src/player.c'], dependencies: deps, install: true)
test('channels', executable('test-channels', ['tests/test-channels.c', 'src/channels.c'], dependencies: [dependency('glib-2.0')]))
install_data('org.bananui.TV.desktop', install_dir: get_option('datadir') / 'applications')
endif
