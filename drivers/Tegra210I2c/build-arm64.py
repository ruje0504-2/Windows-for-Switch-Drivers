#!/usr/bin/env python3
"""Build the ARM64 SpbCx driver with the staged 26100 WDK/SDK and KMDF 1.15."""
import argparse
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess


def tool(variable, name):
    configured = os.environ.get(variable) or shutil.which(name)
    return configured or str(Path('/opt/homebrew/opt/llvm/bin') / name)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path, help='Directory for objects, SYS and command log')
    out = parser.parse_args().output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    driver = Path(__file__).resolve().parent
    repo = driver.parent.parent
    cache = Path(os.environ.get('SWITCH_WDK_CACHE', Path.home() / '.local/share/mesa-switch-woa-build'))
    version = '10.0.26100.0'
    wdk = cache / 'wdk/c'
    km = wdk / 'Include' / version
    sdk = cache / 'sdk/c/Include' / version
    lib = wdk / 'Lib' / version / 'km/ARM64'
    kmdf = wdk / 'Lib/wdf/kmdf/arm64/1.15'

    flags = ['--target=aarch64-pc-windows-msvc', '/nologo', '/c', '/kernel', '/GS-', '/Gy', '/Zl',
             '/O2', '/W4', '/WX', '/std:c11', '/clang:-ffreestanding', '/D_ARM64_', '/DARM64',
             '/D_WIN64', '/D_WIN32_WINNT=0x0A00', '/DNTDDI_VERSION=0x0A000008', '/DWINVER=0x0A00',
             '/DKMDF_VERSION_MAJOR=1', '/DKMDF_VERSION_MINOR=15', '/DPOOL_NX_OPTIN=1']
    flags += ['-Wno-' + warning for warning in (
        'unused-parameter', 'microsoft-anon-tag', 'ignored-pragma-intrinsic', 'pragma-pack',
        'invalid-token-paste', 'unknown-pragmas', 'ignored-attributes', 'nonportable-include-path')]
    flags += ['/imsvc' + str(path) for path in (
        km/'km/crt', km/'km', km/'shared', sdk/'shared', sdk/'ucrt',
        wdk/'Include/wdf/kmdf/1.15', km/'km/spb/1.0')]

    commands = []
    objects = []
    for source in (driver/'src/tegra210i2c.c', repo/'tools/kmdf_support.c'):
        obj = out/(source.stem + '.obj')
        objects.append(obj)
        commands.append([tool('CLANG_CL', 'clang-cl'), *flags, '/clang:-MMD', '/clang:-MF',
                         '/clang:' + str(obj.with_suffix('.d')), '/Fo' + str(obj), '--', source])
    resource = out/'version.res'
    commands.append([tool('LLVM_RC', 'llvm-rc'), '/no-preprocess', '/FO', os.path.relpath(resource),
                     os.path.relpath(driver/'tegra210i2c.rc')])
    commands.append([tool('LLD_LINK', 'lld-link'), '/nologo', '/driver', '/subsystem:native,10.0',
                     '/machine:arm64', '/entry:FxDriverEntry', '/nodefaultlib', '/release', '/timestamp:0',
                     '/opt:ref', '/opt:icf', '/tsaware:no', '/section:.text,ERP', '/section:.rdata,RP',
                     '/section:.data,RWP', '/section:.pdata,RP', '/section:INIT,ERD',
                     '/out:' + str(out/'tegra210i2c.sys'), *objects, resource, kmdf/'WdfDriverEntry.lib',
                     kmdf/'WdfLdr.lib', lib/'ntoskrnl.lib', lib/'hal.lib', lib/'ntstrsafe.lib',
                     lib/'BufferOverflowFastFailK.lib', lib/'spb/1.0/spbcxstubs.lib'])

    commands = [[str(arg) for arg in command] for command in commands]
    (out/'commands.json').write_text(json.dumps(commands, indent=2) + '\n')
    with (out/'wdk.log').open('w') as log:
        for args in commands:
            print(shlex.join(args), file=log, flush=True)
            result = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            log.write(result.stdout)
            if result.returncode or 'warning:' in result.stdout.lower():
                raise SystemExit(result.stdout or f'{args[0]} exited {result.returncode}')
    print('Built', out/'tegra210i2c.sys')


if __name__ == '__main__':
    main()
