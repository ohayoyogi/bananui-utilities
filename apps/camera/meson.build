deps = [dependency('bananui2'), dependency('gio-unix-2.0'), dependency('pangocairo')]
executable('bananui-camera', ['src/main.c', 'src/ppm.c'], dependencies: deps, install: true)
test('ppm', executable('test-ppm', ['tests/test-ppm.c', 'src/ppm.c'], dependencies: [dependency('glib-2.0'), dependency('cairo')]))
install_data('org.bananui.Camera.desktop', install_dir: get_option('datadir') / 'applications')
