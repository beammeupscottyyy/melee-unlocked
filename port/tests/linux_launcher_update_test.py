"""The Linux launcher's update, end to end, against a stand-in release served on 127.0.0.1 (never GitHub).

The built launcher, copied into an install folder with a player's files, runs `MeleeUnlocked --update` (the Play
page's Update and restart without a window). The stand-in answers the release list as GitHub's API does (asset
size and SHA-256 digest) and serves a release .tar.gz shaped like the real package. A download whose digest does
not match and an archive with an entry outside its release folder are refused with the install untouched; the
good one is unpacked, copied in by update.sh with the player's files kept, and the new version starts.
Usage: linux_launcher_update_test.py <built MeleeUnlocked> [evidence folder]
"""
import hashlib
import http.server
import io
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import threading
import time

launcher = Path(sys.argv[1]).resolve()
evidence = Path(sys.argv[2]).resolve() if len(sys.argv) > 2 else None
NEW = '9.9.9'
RELEASE = f'MeleeUnlocked-{NEW}'
ASSET = f'{RELEASE}-linux-x86_64.tar.gz'
USER_FILES = ('User/GC/CardA/MemoryCardA.USA.raw', 'User/Slippi/user.json', 'port-settings.ini', 'launcher.ini',
              'Replays/Game_20261128T120000.slp', 'Mods/Discs/Akaneia.iso')


def package(stray=False):
    """A release .tar.gz made as tools/package_linux_release.py makes it (tarfile, w:gz, one root folder)."""
    buffer = io.BytesIO()
    with tempfile.TemporaryDirectory(prefix='mu-update-release-') as temporary:
        folder = Path(temporary) / RELEASE
        (folder / 'Sys').mkdir(parents=True)
        (folder / 'lib').mkdir()
        (folder / 'tools').mkdir()
        # The new version's launcher and game: they say which version started, and with what.
        (folder / 'MeleeUnlocked').write_text(
            '#!/bin/sh\ncd "$(dirname "$0")" && printf "%s\\n" "' + NEW + '" "$@" > started-version.txt\n')
        (folder / 'melee_source').write_text('#!/bin/sh\necho ' + NEW + '\n')
        (folder / 'tools/7zr').write_text('#!/bin/sh\nexit 0\n')
        for name in ('MeleeUnlocked', 'melee_source', 'tools/7zr'):
            (folder / name).chmod(0o755)
        (folder / 'Sys/codehandler.bin').write_bytes(b'new codehandler')
        (folder / 'lib/libbig.so').write_bytes(os.urandom(1_500_000))   # over the updater's 1 MB floor
        (folder / 'BUILD-INFO.txt').write_text(NEW + '\n')
        with tarfile.open(fileobj=buffer, mode='w:gz', compresslevel=6) as tar:
            tar.add(folder, arcname=RELEASE)
            if stray:
                extra = tarfile.TarInfo('Other/stray.txt')
                extra.size = 1
                tar.addfile(extra, io.BytesIO(b'x'))
    return buffer.getvalue()


class Release:
    """What the stand-in serves for one run."""
    archive = b''
    digest = ''
    requests = []


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        Release.requests.append(self.path)
        base = f'http://127.0.0.1:{self.server.server_port}'
        if self.path.startswith('/repos/hero88go/melee-unlocked/releases'):
            assets = [{'name': ASSET, 'size': len(Release.archive), 'digest': 'sha256:' + Release.digest,
                       'browser_download_url': f'{base}/Hero88go/melee-unlocked/releases/download/v{NEW}/{ASSET}'},
                      # The Windows zip of the same release: Linux must never pick it.
                      {'name': f'{RELEASE}-win64.zip', 'size': 5, 'digest': 'sha256:' + '0' * 64,
                       'browser_download_url': f'{base}/Hero88go/melee-unlocked/releases/download/v{NEW}/{RELEASE}-win64.zip'}]
            body = json.dumps([{'tag_name': 'v' + NEW, 'published_at': '2026-11-28T12:00:00Z', 'draft': False,
                                'body': '## Fixes\n- A stand-in release.', 'assets': assets}]).encode()
            kind = 'application/json'
        elif self.path == f'/Hero88go/melee-unlocked/releases/download/v{NEW}/{ASSET}':
            body, kind = Release.archive, 'application/gzip'
        else:
            self.send_response(404)
            self.end_headers()
            return
        self.send_response(200)
        self.send_header('Content-Type', kind)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def make_install(root):
    install = root / 'Melee Unlocked'
    install.mkdir()
    shutil.copyfile(launcher, install / 'MeleeUnlocked')
    (install / 'MeleeUnlocked').chmod(0o755)
    (install / 'melee_source').write_text('#!/bin/sh\necho old\n')
    (install / 'melee_source').chmod(0o755)
    (install / 'Sys').mkdir()
    (install / 'Sys/codehandler.bin').write_bytes(b'old codehandler')
    for name in USER_FILES:
        (install / name).parent.mkdir(parents=True, exist_ok=True)
        (install / name).write_text('player data: ' + name)
    return install


def snapshot(folder):
    return {str(p.relative_to(folder)): p.read_bytes() for p in sorted(folder.rglob('*')) if p.is_file()}


def run_update(install, env):
    result = subprocess.run([str(install / 'MeleeUnlocked'), '--update'], env=env, capture_output=True, text=True, timeout=120,
                            cwd=str(install.parent))   # started from another folder: the restart must still find it
    return result


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
base = f'http://127.0.0.1:{server.server_port}'
report = []
with tempfile.TemporaryDirectory(prefix='mu-launcher-update-') as temporary:
    root = Path(temporary)
    env = dict(os.environ, MELEE_UPDATER_TEST_BASE=base, HOME=str(root / 'home'), XDG_DATA_HOME=str(root / 'home/.local/share'),
               DISPLAY='', WAYLAND_DISPLAY='', SDL_VIDEODRIVER='invalid-for-test', SDL_AUDIODRIVER='dummy')

    # 1. A download that does not match the release's SHA-256: refused, nothing changes.
    Release.archive = package()
    Release.digest = hashlib.sha256(Release.archive + b'other').hexdigest()
    case = root / 'digest'
    case.mkdir()
    install = make_install(case)
    before = snapshot(install)
    result = run_update(install, env)
    report.append(('digest mismatch', result.returncode, result.stdout))
    assert result.returncode == 1, (result.returncode, result.stdout, result.stderr)
    assert 'checksum does not match the release' in result.stdout, result.stdout
    after = snapshot(install)
    after.pop('launcher.log', None)
    assert after == before, sorted(set(after) ^ set(before))
    print('ok   a download that does not match the release digest is refused and the install is untouched')

    # 2. The right digest, but an entry outside the release folder: refused, the archive removed, nothing changes.
    Release.archive = package(stray=True)
    Release.digest = hashlib.sha256(Release.archive).hexdigest()
    case = root / 'stray'
    case.mkdir()
    install = make_install(case)
    before = snapshot(install)
    result = run_update(install, env)
    report.append(('entry outside the release folder', result.returncode, result.stdout))
    assert result.returncode == 1, (result.returncode, result.stdout, result.stderr)
    assert 'unexpected contents' in result.stdout, result.stdout
    after = snapshot(install)
    after.pop('launcher.log', None)
    assert after == before, sorted(set(after) ^ set(before))
    print('ok   an archive with an entry outside its release folder is refused and the install is untouched')

    # 3. The good release: verified, unpacked, copied in by update.sh, the player's files kept, the new version started.
    Release.archive = package()
    Release.digest = hashlib.sha256(Release.archive).hexdigest()
    Release.requests = []
    case = root / 'good'
    case.mkdir()
    install = make_install(case)
    user_before = {name: (install / name).read_bytes() for name in USER_FILES}
    result = run_update(install, env)
    report.append(('good release', result.returncode, result.stdout))
    assert result.returncode == 0, (result.returncode, result.stdout, result.stderr)
    assert 'Update available: ' + NEW in result.stdout and 'Installing Melee Unlocked ' + NEW in result.stdout, result.stdout
    started = install / 'started-version.txt'
    for _ in range(600):
        if started.exists() and not (install / 'update.sh').exists():
            break
        time.sleep(0.1)
    assert started.exists(), ((install / 'update.log').read_text() if (install / 'update.log').exists() else 'no update.log')
    log = (install / 'update.log').read_text()
    report.append(('update.log', 0, log))
    assert started.read_text().split('\n')[:2] == [NEW, '--update'], started.read_text()
    assert (install / 'melee_source').read_text() == '#!/bin/sh\necho ' + NEW + '\n'
    assert (install / 'Sys/codehandler.bin').read_bytes() == b'new codehandler'
    assert (install / 'BUILD-INFO.txt').read_text() == NEW + '\n'
    for name in ('MeleeUnlocked', 'melee_source', 'tools/7zr'):
        assert os.stat(install / name).st_mode & stat.S_IXUSR, name
    for name, data in user_before.items():
        assert (install / name).read_bytes() == data, name
    for name in ('update.tar.gz', 'update_tmp', 'update.sh'):
        assert not (install / name).exists(), name
    assert 'copying from update_tmp/' + RELEASE in log and 'restarting application' in log and 'done' in log, log
    assert 'had not closed' not in log, log   # the launcher closed on its own, at once, and was not ended
    assert all(path.startswith(('/repos/hero88go/melee-unlocked/releases', '/Hero88go/melee-unlocked/releases/download/v' + NEW + '/' + ASSET))
               for path in Release.requests), Release.requests
    assert not any('win64' in path for path in Release.requests), Release.requests
    print('ok   the release is verified, unpacked and copied in; settings, saves, replays and mods are kept')
    print('ok   the launcher restarts into ' + NEW + ' (started-version.txt: ' + ' '.join(started.read_text().split()) + ')')
    if evidence:
        evidence.mkdir(parents=True, exist_ok=True)
        with open(evidence / 'linux_launcher_update.txt', 'w', encoding='utf-8') as out:
            for title, code, text in report:
                out.write(f'### {title}: exit {code}\n{text}\n')
            out.write('### requests to the stand-in\n' + '\n'.join(Release.requests) + '\n')
            out.write('### install after the update\n' + '\n'.join(sorted(snapshot(install))) + '\n')
server.shutdown()
print('PASS: the Linux launcher installs an update as Windows does: digest checked, archive checked, player files kept, restarted')
