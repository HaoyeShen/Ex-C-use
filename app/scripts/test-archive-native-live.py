"""Exercise native inventory against a disposable AppKit app, never a user app.

Requires a built release ecu-client and Accessibility + Screen Recording access.
The session captures only this test process's own temporary window.
"""
import asyncio
import os
import plistlib
import re
import subprocess
import sys
import tempfile
import uuid
from pathlib import Path

APP = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))
from ecu_test_bridge import app_connection


async def exercise(home, fixture, bundle, binary):
    env = dict(PATH='/usr/bin:/bin:/usr/sbin:/sbin', HOME=str(home), CFFIXED_USER_HOME=str(home))
    procs = []
    log = home / 'fixture.log'
    with log.open('wb') as output, (home / 'client.log').open('wb') as diagnostic:
        try:
            procs.append(subprocess.Popen([str(fixture)], env=env, stdout=output, stderr=output))
            async with app_connection() as (port, bridge):
                async with asyncio.timeout(8):
                    while not log.exists() or b'windows normal=' not in log.read_bytes():
                        if procs[0].poll() is not None:
                            raise RuntimeError('Fixture stopped')
                        await asyncio.sleep(.05)
                procs.append(subprocess.Popen(
                    [str(binary), 'connect', '--brain', f'ws://127.0.0.1:{port}', '--target-app', bundle,
                     '--capture', 'app', '--mode', 'background', '--fps', '4', '--once', '30'],
                    env=env, stdout=diagnostic, stderr=diagnostic))
                await bridge.ready(procs[-1])
                listed = await bridge.call('native_windows')
                assert listed['native_windows'] and all(w['app_id'] == bundle for w in listed['native_windows']), listed
                # Titles are optional and may be redacted. Match the generated
                # bundle AND the normal window number printed by this fixture.
                identity = re.search(rb"windows normal=(\d+) ", log.read_bytes())
                assert identity
                window = next(w for w in listed['native_windows'] if w['id'] == int(identity[1]))
                assert all(len(w['bounds']) == 4 for w in listed['native_windows'])
                print('PASS real native window list remains in isolated app capture')
                controls = await bridge.call('native_controls', window_id=window['id'])
                assert controls['selected_window']['id'] == window['id']
                controls = controls['native_table']
                button = next(e for e in controls['elements'] if e.get('title') == 'standard' or e.get('id') == 'standard')
                assert controls['table'] and button['n']
                print('PASS real native controls include the selected window button')
                result = await bridge.call('step', lines=[f"press #{button['n']}"], expected_table=controls['table'], after_ms=0)
                assert result['results'][0].endswith('(ok)'), result
                async with asyncio.timeout(3):
                    while b'ACK standard native' not in log.read_bytes():
                        await asyncio.sleep(.02)
                assert log.read_bytes().count(b'ACK standard native') == 1
                print('PASS indexed accessibility press reached exactly one isolated button')
                await bridge.call('finish_control')
        finally:
            for process in reversed(procs):
                if process.poll() is None:
                    process.terminate()
                process.wait(timeout=4)


async def main():
    if sys.platform != 'darwin':
        raise SystemExit('Requires macOS')
    binary = APP / '.build/release/ecu-client'
    if not binary.is_file():
        raise SystemExit('Build ecu-client in release mode before running this test')
    with tempfile.TemporaryDirectory(prefix='cua-native.', dir='/tmp') as temp:
        folder = Path(temp)
        os.environ.update(HOME=temp, CFFIXED_USER_HOME=temp)
        bundle = 'local.ex-c-use.native-test.' + uuid.uuid4().hex
        app = folder / 'NativeFixture.app'
        fixture = app / 'Contents/MacOS/NativeFixture'
        fixture.parent.mkdir(parents=True)
        (app / 'Contents/Info.plist').write_bytes(plistlib.dumps(dict(
            CFBundleExecutable='NativeFixture', CFBundleIdentifier=bundle, CFBundlePackageType='APPL',
            CFBundleName='NativeFixture', NSPrincipalClass='NSApplication', LSUIElement=True)))
        subprocess.run(['swiftc', '-O', APP / 'TestSupport/ControlFixture.swift', '-o', fixture], check=True)
        subprocess.run(['/usr/bin/codesign', '--force', '--sign', '-', app], check=True)
        await exercise(folder, fixture, bundle, binary)


if __name__ == '__main__':
    asyncio.run(main())
