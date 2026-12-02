#!/usr/bin/env python3
"""Install the generated greetd config without replacing administrator state."""

import os
from pathlib import Path
import sys

source = Path(sys.argv[1])
contents = source.read_bytes()
destination = Path(sys.argv[2])
if not destination.is_absolute() or '..' in destination.parts:
    raise SystemExit('deployment config destination must be absolute without parent components')
destination = Path(os.environ.get('DESTDIR') or '/') / destination.relative_to('/')
destination.parent.mkdir(parents=True, exist_ok=True)
try:
    descriptor = os.open(destination, os.O_CREAT | os.O_EXCL | os.O_WRONLY | os.O_NOFOLLOW, 0o644)
except FileExistsError:
    print(f'Preserving existing greetd config: {destination}')
else:
    with os.fdopen(descriptor, 'wb') as output:
        output.write(contents)
        os.fchmod(output.fileno(), 0o644)
    print(f'Installing missing greetd config: {destination}')
