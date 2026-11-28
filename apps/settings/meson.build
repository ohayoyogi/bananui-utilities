deps = [dependency('bananui2'), dependency('gio-unix-2.0'), dependency('pangocairo')]
gsound = dependency('gsound', required: get_option('settings_sound_preview'))
preview_args = gsound.found() ? ['-DHAVE_GSOUND'] : []
executable('bananui-settings', ['src/main.c', 'src/audio.c', 'src/preview.c', 'src/ini.c', 'src/manner.c', 'src/plugins.c'], dependencies: deps + [gsound], c_args: preview_args, install: true)
test('ini', executable('test-ini', ['tests/test-ini.c', 'src/ini.c'], dependencies: dependency('glib-2.0')))

test('manner', executable('test-manner', ['tests/test-manner.c', 'src/manner.c'], dependencies: dependency('glib-2.0')))

executable('settings-mock-feedback', 'tests/mock-feedback.c', dependencies: dependency('gio-2.0'))
test('plugins', executable('test-plugins', ['tests/test-plugins.c', 'src/plugins.c'], dependencies: dependency('glib-2.0')))
install_data('org.bananui.Settings.desktop', install_dir: get_option('datadir') / 'applications')

test('audio', executable('test-audio', ['tests/test-audio.c', 'src/audio.c', 'src/ini.c'], dependencies: dependency('glib-2.0')))

test('preview', executable('test-preview', ['tests/test-preview.c', 'src/preview.c'], dependencies: [dependency('gio-2.0'), gsound], c_args: preview_args))
