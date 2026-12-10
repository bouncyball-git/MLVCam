#!/bin/sh
# Copyright (C) 2026 bouncyball
# Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
# SPDX-License-Identifier: GPL-2.0-or-later

# Which loops of the hot code the compiler turns into NEON for arm64 Android (the app's flags:
# -O3, armv8-a), from clang's remarks: each loop vectorized (its width) or not (why), with its
# source line.
#
#   tools/vectorize-report.sh [files...]     (default: the frames' hot paths)
#
# NDK: $ANDROID_NDK_HOME, else the newest under ~/Android/Sdk/ndk.
set -eu
cd "$(dirname "$0")/.."
NDK=${ANDROID_NDK_HOME:-$(ls -d "$HOME"/Android/Sdk/ndk/* 2>/dev/null | sort -V | tail -1)}
[ -d "$NDK" ] || { echo "no NDK (set ANDROID_NDK_HOME)"; exit 1; }
cmake -S . -B build-android -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 >/dev/null
[ $# -gt 0 ] || set -- core/rec/bayer.cpp core/mlv/mlv_writer.cpp core/lj92/lj92_encoder.cpp core/lj92/lj92_decoder.cpp \
    core/play/render.cpp third_party/liblj92/lj92.c
python3 - "$@" <<'EOF'
import json, os, re, shlex, subprocess, sys
db = {os.path.realpath(e['file']): e for e in json.load(open('build-android/compile_commands.json'))}
for f in sys.argv[1:]:
    e = db.get(os.path.realpath(f))
    if not e:
        print(f'{f}: not built'); continue
    args = shlex.split(e['command'])
    o = args.index('-o'); del args[o:o + 2]
    args += ['-o', '/dev/null', '-Rpass=loop-vectorize', '-Rpass-missed=loop-vectorize', '-Rpass-analysis=loop-vectorize']
    r = subprocess.run(args, cwd=e['directory'], capture_output=True, text=True)
    src = open(f).read().split('\n')
    seen = {}
    for m in re.finditer(r'^(\S+?):(\d+):\d+: remark: (.*?) \[-Rpass[^\]]*\]$', r.stderr, re.M):
        path, line, text = m.group(1), int(m.group(2)), m.group(3)
        if os.path.realpath(os.path.join(e['directory'], path)) != os.path.realpath(f): continue   # (headers' loops)
        # a loop vectorized: its width; else the reason (an analysis remark over the bare "not vectorized")
        if 'vectorized loop' in text: seen[line] = ('yes', text.replace('vectorized loop ', ''))
        elif seen.get(line, ('no',))[0] == 'no':
            if line not in seen or 'loop not vectorized' in seen[line][1]: seen[line] = ('no', text)
    print(f'== {f}')
    for line in sorted(seen):
        ok, text = seen[line]
        code = src[line - 1].strip()[:70] if line <= len(src) else ''
        print(f'  {line:5d} {"NEON" if ok == "yes" else "----"}  {code}')
        print(f'        {text[:150]}')
EOF
