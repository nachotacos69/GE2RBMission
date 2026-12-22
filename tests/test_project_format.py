#!/usr/bin/env python3
"""Host regression tests for compressed project format 09."""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main():
    with tempfile.TemporaryDirectory(prefix='ge2rb-project-test-') as tmp:
        exe = Path(tmp) / 'project-format-test'
        subprocess.run([
            'cc', '-std=c11', '-O2', '-Wall', '-Wextra',
            '-I', str(ROOT / 'src/PSVITA'),
            str(ROOT / 'tests/project_format_test.c'),
            str(ROOT / 'src/PSVITA/project_format.c'),
            str(ROOT / 'src/PSVITA/vendor/miniz/miniz.c'),
            str(ROOT / 'src/PSVITA/vendor/miniz/miniz_tdef.c'),
            str(ROOT / 'src/PSVITA/vendor/miniz/miniz_tinfl.c'),
            '-o', str(exe),
        ], check=True)
        subprocess.run([str(exe), *sys.argv[1:]], check=True)
        storage_exe = Path(tmp) / 'storage-test'
        subprocess.run([
            'cc', '-std=gnu11', '-O2', '-Wall', '-Wextra',
            '-I', str(ROOT / 'src/PSVITA'),
            str(ROOT / 'tests/storage_test.c'),
            str(ROOT / 'src/PSVITA/storage.c'),
            '-o', str(storage_exe),
        ], check=True)
        subprocess.run([str(storage_exe), tmp], check=True)
    print('Project format passed: round-trip, bounds, corruption, and staged backup checks')


if __name__ == '__main__':
    main()
