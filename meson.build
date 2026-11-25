project('bananui-settings', 'c', version: '0.1.0', license: 'MIT', default_options: ['buildtype=debugoptimized', 'c_std=gnu11', 'warning_level=2', 'werror=true'])
deps = [dependency('bananui2'), dependency('gio-unix-2.0'), dependency('pangocairo')]
add_project_arguments('-Wno-unused-parameter', language: 'c')
executable('bananui-settings', ['src/main.c', 'src/ini.c', 'src/manner.c', 'src/plugins.c'], dependencies: deps, install: true)
test('ini', executable('test-ini', ['tests/test-ini.c', 'src/ini.c'], dependencies: dependency('glib-2.0')))

test('manner', executable('test-manner', ['tests/test-manner.c', 'src/manner.c'], dependencies: dependency('glib-2.0')))

executable('mock-feedback', 'tests/mock-feedback.c', dependencies: dependency('gio-2.0'))
test('plugins', executable('test-plugins', ['tests/test-plugins.c', 'src/plugins.c'], dependencies: dependency('glib-2.0')))
