# SPDX-License-Identifier: GPL-2.0-only
"""Install one checked firmware set and roll back interrupted replacements."""
import fcntl
import hashlib
import os
from pathlib import Path
import signal
import sys
from tempfile import TemporaryDirectory


def install(folder, name, blob, dtb, manifest):
    if Path(name).name != name or not name.endswith('.uImage'):
        raise ValueError('Expected a firmware filename')
    parts = {name: blob, 'UF-WIFI.dtb': dtb}
    expected = ''.join(f'{hashlib.sha256(data).hexdigest()}  {path}\n' for path, data in parts.items())
    if manifest != expected.encode():
        raise ValueError('Inconsistent firmware set')
    # Publish the manifest last. A reader racing the writer must still verify
    # both digests. Keep the rollback links intact even during recovery.
    parts['SHA256SUMS'] = manifest
    folder.mkdir(exist_ok=True)
    lock = os.open(folder, os.O_RDONLY | os.O_DIRECTORY)
    try:
        fcntl.flock(lock, fcntl.LOCK_EX)
        with TemporaryDirectory(dir=folder, prefix='.uf-stage-') as tmp:
            stage = Path(tmp)
            pending = folder/('.uf-previous-' + name)

            def restore(reason):
                if pending.is_symlink() or (pending/'ready').read_bytes() != b'UF-WIFI\n':
                    raise ValueError('Unrecognized recovery directory')
                rollback = stage/reason
                rollback.mkdir()
                for path in parts:
                    if (pending/path).exists():
                        os.link(pending/path, rollback/path)
                        os.replace(rollback/path, folder/path)
                    else:
                        (folder/path).unlink(missing_ok=True)
                os.fsync(lock)
                pending.rename(rollback/'recovered')
                os.fsync(lock)

            if pending.exists():
                restore('interrupted')
            previous = stage/'old'
            previous.mkdir()
            for path, data in parts.items():
                target = folder/path
                if target.is_symlink() or (target.exists() and not target.is_file()):
                    raise ValueError(f'Unexpected output type for {path}')
                if target.exists():
                    os.link(target, previous/path)
                with (stage/path).open('xb') as f:
                    if path == name:
                        os.fchmod(f.fileno(), 0o600)
                    f.write(data)
                    f.flush()
                    os.fsync(f.fileno())
            with (previous/'ready').open('xb') as f:
                f.write(b'UF-WIFI\n')
                f.flush()
                os.fsync(f.fileno())
            old = os.open(previous, os.O_RDONLY | os.O_DIRECTORY)
            try:
                os.fsync(old)
            finally:
                os.close(old)
            previous.rename(pending)
            os.fsync(lock)
            try:
                for path in parts:
                    os.replace(stage/path, folder/path)
                os.fsync(lock)
            except BaseException:
                restore('failed')
                raise
            pending.rename(stage/'complete')
            os.fsync(lock)
    finally:
        os.close(lock)


if __name__ == '__main__':
    def stop(signum, frame):
        raise SystemExit(128 + signum)

    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGHUP, stop)
    source, dest, artifact = sys.argv[1:]
    install(Path(dest), artifact, *((Path(source)/path).read_bytes()
                                   for path in (artifact, 'UF-WIFI.dtb', 'SHA256SUMS')))
