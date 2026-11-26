gio = dependency('gio-unix-2.0')
store = static_library('contacts-store', 'src/store.c', dependencies: gio)
executable('bananui-contacts', 'src/main.c', link_with: store, dependencies: [gio, dependency('bananui2'), dependency('pangocairo')], install: true)
daemon = executable('bananui-calllogd', 'src/calllogd.c', link_with: store, dependencies: gio, install: true)
test('storage', executable('test-storage', 'tests/storage.c', link_with: store, dependencies: gio))
# CallHistory: the missed call notification opens the call history with it.
install_data('org.bananui.Contacts.desktop', 'org.bananui.CallHistory.desktop',
  install_dir: 'share/applications')
gnome = import('gnome')
fake = gnome.gdbus_codegen('fake-wroomd', 'tests/fake-wroomd.xml', interface_prefix: 'de.abscue.obp.Wroomd.', namespace: 'Fake', object_manager: true)
daemon_test = executable('test-daemon', ['tests/daemon.c', fake], link_with: store, dependencies: gio)
test('daemon-private-bus', find_program('dbus-run-session'), args: ['--', daemon_test, daemon], timeout: 120)
executable('contacts-demo-data', 'tests/demo-data.c', link_with: store, dependencies: gio)
