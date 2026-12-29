#!/usr/bin/env python3
"""Puts a program for the PS5 together. SPDX-License-Identifier: GPL-3.0-or-later   usage: link.py TARGET INPUT...
CMake's configure tests get a plain check that every name exists in the console's libraries; the launcher goes to link.sh."""
import os, subprocess, sys
target, inputs = sys.argv[1], [a for a in sys.argv[2:] if not a.startswith('-Wl')]
sdk = os.environ['PS5_VULKAN_DIR'] + '/.deps/native/ps5-payload-sdk'
if os.path.basename(target).startswith('racrs-') and 'CMakeScratch' not in target and 'TryCompile' not in target:
    sys.exit(subprocess.call(['bash', os.path.dirname(os.path.abspath(__file__)) + '/link.sh', os.path.abspath(target), *inputs]))
lib = sdk + '/target/lib'
sos = [f'{lib}/{f}' for f in sorted(os.listdir(lib)) if f.endswith('.so') and f not in ('libkernel_web.so', 'libScePosixForWebKit.so', 'libkernel_sys.so')]
inputs = [a for a in inputs if a not in ('-lpthread', '-ldl', '-lrt', '-lm', '-pthread', '-lc')]
r = subprocess.run([sdk + '/bin/prospero-lld', '-pie', '-e', 'main', '--allow-multiple-definition', '-o', target, *inputs,
                    f'{lib}/libc++.a', f'{lib}/libc++abi.a', f'{lib}/libunwind.a', '--as-needed', *sos, '--start-group', f'{lib}/libc.a', '--end-group', '--unresolved-symbols=report-all'],
                   capture_output=True, text=True)
sys.stderr.write(r.stderr[-3000:])
sys.exit(r.returncode)
