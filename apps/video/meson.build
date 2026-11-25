deps = [bananui, dependency('gio-unix-2.0'), pango,
  dependency('libavformat', required: get_option('video')), dependency('libavcodec', required: get_option('video')),
  dependency('libavutil', required: get_option('video')), dependency('libswscale', required: get_option('video')),
  dependency('libswresample', required: get_option('video')), dependency('alsa', required: get_option('video')), dependency('threads'), math]
if deps[3].found() and deps[4].found() and deps[5].found() and deps[6].found() and deps[7].found() and deps[8].found()
  executable('bananui-video', ['src/main.c', 'src/player.c', 'src/library.c', 'src/video-core.c'], include_directories: include_directories('../tv/src'), dependencies: deps, install: true)
  install_data('org.bananui.Video.desktop', install_dir: get_option('datadir') / 'applications')
endif
if deps[3].found() and deps[4].found() and deps[5].found()
  generator = executable('generate-video', 'tests/generate.c', dependencies: [deps[3], deps[4], deps[5], math])
  benchmark = executable('benchmark-video', 'tests/bench.c', dependencies: [deps[3], deps[4], deps[5], glib])
  test('video-generated', find_program('tests/generated-test.sh'), args: [generator, benchmark], timeout: 600)
endif
