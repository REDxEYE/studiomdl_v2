#!/usr/bin/env python3
"""Export every stored SFM VCS combo and its JSON metadata, except hero shaders.

Build vcs2glsl with -DSTUDIOMDL_BUILD_VCS_LEGACY_GLSL=ON for DX8/legacy profiles.
The output can contain millions of files; use a fresh directory with enough space and inodes.
"""

import argparse
from collections import Counter
from pathlib import Path
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path, help='SourceFilmmaker install or loose shader directory')
    parser.add_argument('-o', '--output', type=Path, default=Path('shaders'))
    parser.add_argument('--vcs2glsl', type=Path, required=True, help='built vcs2glsl executable')
    args = parser.parse_args()

    root = args.source.resolve()
    archives = sorted(path for path in root.rglob('*') if path.suffix.lower() == '.vcs' and path.is_file())
    shaders = [path for path in archives if 'hero' not in path.stem.lower()]
    if not shaders:
        parser.error(f'no non-hero .vcs archives under {root}')
    executable = args.vcs2glsl.resolve()
    if not executable.is_file():
        parser.error(f'vcs2glsl executable not found: {executable}')

    stems = Counter(path.stem.lower() for path in shaders)
    failed = 0
    for shader in shaders:
        output = args.output.resolve()
        # Loose DX8 vertex and pixel archives can share a stem (e.g. shadowmodel).
        if stems[shader.stem.lower()] > 1:
            output /= shader.relative_to(root).parent
        result = subprocess.run([executable, '--combo-json', '-o', output, shader], check=False)
        failed += result.returncode != 0
        if result.returncode:
            print(f'{shader.relative_to(root)}: export exited with status {result.returncode}', file=sys.stderr)
    print(f'{len(shaders) - failed}/{len(shaders)} archives exported without errors; '
          f'{len(archives) - len(shaders)} hero archives skipped')
    return int(failed != 0)


if __name__ == '__main__':
    sys.exit(main())
