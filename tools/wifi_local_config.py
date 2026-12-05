#!/usr/bin/env python3
# SimpleGo - wifi_local_config.py
# SPDX-License-Identifier: AGPL-3.0
#
# Turns a local Wi-Fi file into an sdkconfig overlay for test builds:
#
#   python tools/wifi_local_config.py WIFI_FILE [OUT]
#
# WIFI_FILE holds the network name on the first line and the password on
# the second (Windows line endings are trimmed). OUT defaults to
# sdkconfig.wifi.local next to the project root, which .gitignore keeps
# out of every commit. Pass it as the last SDKCONFIG_DEFAULTS entry:
#
#   idf.py -DSDKCONFIG_DEFAULTS="devices/esp32p4_jc4880/sdkconfig.defaults;sdkconfig.wifi.local" build
#
# The values are never printed.

import os
import sys


def kconfig_string(value: str) -> str:
    return '"' + value.replace('\\', '\\\\').replace('"', '\\"') + '"'


def main() -> int:
    if len(sys.argv) not in (2, 3):
        print('usage: wifi_local_config.py WIFI_FILE [OUT]', file=sys.stderr)
        return 2
    src = sys.argv[1]
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    out = sys.argv[2] if len(sys.argv) == 3 else os.path.join(root, 'sdkconfig.wifi.local')

    with open(src, 'r', encoding='utf-8') as f:
        lines = [line.rstrip('\r') for line in f.read().split('\n')]
    if len(lines) < 2 or not lines[0]:
        print(f'{src}: expected the network name on line 1 and the password on line 2', file=sys.stderr)
        return 1
    ssid, password = lines[0], lines[1]
    if len(ssid.encode()) > 32 or len(password.encode()) > 64:
        print(f'{src}: network name over 32 or password over 64 bytes', file=sys.stderr)
        return 1

    with open(out, 'w', encoding='utf-8', newline='\n') as f:
        f.write('# Local Wi-Fi for test builds, made by tools/wifi_local_config.py.\n')
        f.write('# Never commit this file.\n')
        f.write(f'CONFIG_SIMPLEGO_WIFI_SSID={kconfig_string(ssid)}\n')
        f.write(f'CONFIG_SIMPLEGO_WIFI_PASSWORD={kconfig_string(password)}\n')
    print(f'wrote {out} (network name {len(ssid)} characters, password {len(password)} characters)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
