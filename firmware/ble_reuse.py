from pathlib import Path

Import('env')

# Keep the reusable-server adapter local to this build. The installed SDK is shared.
framework = Path(env.PioPlatform().get_package_dir('framework-arduinoespressif32'))
original = framework / 'libraries' / 'BLE'
libraries = Path(env.subst('$BUILD_DIR')) / 'y1-libraries'
local = libraries / 'BLE'
friend = '\n\tfriend class BLEDevice;'
header_edits = {
    'BLEDevice.h': [('\n\tstatic BLEAddress  getAddress()', '\n\tstatic void restoreServer(BLEService* control, BLEService* lock);\n\tstatic BLEAddress  getAddress()')],
    'BLEServer.h': [('class BLEServiceMap {', 'class BLEServiceMap {' + friend)],
    'BLEService.h': [('class BLECharacteristicMap {', 'class BLECharacteristicMap {' + friend)],
    'BLECharacteristic.h': [('class BLEDescriptorMap {', 'class BLEDescriptorMap {' + friend),
                             ('friend class BLEServer;', 'friend class BLEServer;' + friend)],
    'BLEDescriptor.h': [('friend class BLECharacteristic;', 'friend class BLECharacteristic;' + friend)],
}
for source in original.rglob('*'):
    if not source.is_file():
        continue
    target = local / source.relative_to(original)
    data = source.read_bytes()
    if source.name in header_edits:
        text = data.decode('utf-8').replace('\r\n', '\n')
        for before, after in header_edits[source.name]:
            if text.count(before) != 1:
                raise RuntimeError(f'Incompatible Arduino BLE header: {source.name}')
            text = text.replace(before, after)
        data = text.encode('utf-8')
    if not target.exists() or target.read_bytes() != data:
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
env.Prepend(LIBSOURCE_DIRS=[str(libraries)])
