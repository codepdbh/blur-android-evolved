#!/usr/bin/env python3
"""Build android/app/src/main/cpp/symbol_order.txt from simpleperf profiles.

The lifted game is ~520 MB of ARM64 code; a race executes ~14 MB of it, spread
over the whole library. Phones with 4 GB keep only a few tens of MB of it in the
page cache, so scattered hot functions refault constantly. lld links the
functions listed here first, hottest first, so the hot set is contiguous.

Record on the device (the app is profileable, no root needed):
  adb shell simpleperf record --app com.androidevolved.blur -e cpu-clock:u \
      -f 1000 --duration 170 -o /data/local/tmp/blur_perf.data
  adb pull /data/local/tmp/blur_perf.data race.data
Then, with the unstripped library of the same build that was profiled:
  python scripts/symbol_order.py --lib <obj>/arm64-v8a/libblur_android.so \
      race.data [menu.data ...]
Profiles of different builds can be merged: samples are mapped to function
names, which stay stable across builds.
"""
import argparse
import bisect
import collections
import glob
import os
import re
import subprocess

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def ndk_tool(sdk, relative):
    matches = sorted(glob.glob(os.path.join(sdk, 'ndk', '*', relative)))
    if not matches:
        raise SystemExit('NDK tool not found: ' + relative)
    return matches[-1]


def functions(nm, library):
    output = subprocess.run([nm, '-n', '--defined-only', '-S', library],
                            check=True, capture_output=True, text=True).stdout
    table = []
    for line in output.splitlines():
        parts = line.split(None, 3)
        if len(parts) == 4 and parts[2] in ('t', 'T'):
            table.append((int(parts[0], 16), int(parts[1], 16), parts[3].strip()))
    return table


def samples(simpleperf, data):
    dsos = subprocess.run([simpleperf, 'report', '-i', data, '--sort', 'dso'],
                          check=True, capture_output=True, text=True).stdout
    found = re.search(r'(\S*libblur_android\.so)', dsos)
    if not found:
        raise SystemExit(data + ': no libblur_android.so samples')
    report = subprocess.run([simpleperf, 'report', '-i', data, '--dsos', found.group(1),
                             '--sort', 'vaddr_in_file', '-n'],
                            check=True, capture_output=True, text=True).stdout
    for line in report.splitlines():
        match = re.match(r'\s*[\d.]+%\s+(\d+)\s+0x([0-9a-f]+)', line)
        if match:
            yield int(match.group(2), 16), int(match.group(1))


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--lib', required=True, help='unstripped libblur_android.so of the profiled build')
    parser.add_argument('--sdk', default=os.environ.get('ANDROID_HOME') or
                        os.path.join(os.path.expanduser('~'), 'AppData', 'Local', 'Android', 'Sdk'))
    parser.add_argument('--out', default=os.path.join(ROOT, 'android', 'app', 'src', 'main', 'cpp', 'symbol_order.txt'))
    parser.add_argument('--keep', action='store_true', help='merge with the functions already in --out')
    parser.add_argument('profiles', nargs='+')
    arguments = parser.parse_args()
    host = 'windows-x86_64' if os.name == 'nt' else 'linux-x86_64'
    suffix = '.exe' if os.name == 'nt' else ''
    nm = ndk_tool(arguments.sdk, f'toolchains/llvm/prebuilt/{host}/bin/llvm-nm{suffix}')
    simpleperf = ndk_tool(arguments.sdk, f'simpleperf/bin/{"windows" if os.name == "nt" else "linux"}/x86_64/simpleperf{suffix}')
    table = functions(nm, arguments.lib)
    starts = [entry[0] for entry in table]
    hits = collections.Counter()
    for data in arguments.profiles:
        for address, count in samples(simpleperf, data):
            index = bisect.bisect_right(starts, address) - 1
            if index >= 0 and address < table[index][0] + max(table[index][1], 1):
                hits[table[index][2]] += count
    order = [name for name, _ in hits.most_common()]
    if arguments.keep and os.path.exists(arguments.out):
        known = set(order)
        order += [line.strip() for line in open(arguments.out) if line.strip() and line.strip() not in known]
    size = {entry[2]: entry[1] for entry in table}
    with open(arguments.out, 'w', newline='\n') as output:
        output.write(''.join(name + '\n' for name in order))
    print(f'{len(order)} functions, {sum(size.get(name, 0) for name in order) / 1048576:.1f} MB -> {arguments.out}')


if __name__ == '__main__':
    main()
