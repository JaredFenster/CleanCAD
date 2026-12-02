"""Verified prebuilt updates from this project's public GitHub releases."""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import ssl
import stat
import subprocess
import time
import urllib.error
import urllib.parse
import urllib.request
import zipfile

from ._updater import digest, git_environment, relative_file, verify_package

REPOSITORY = 'JaredFenster/CleanCAD'
API = 'https://api.github.com/repos/' + REPOSITORY + '/'
MAX_ARCHIVE = 2 * 1024**3
MAX_EXPANDED = 6 * 1024**3


def platform_key():
    if platform.machine().lower() not in ('amd64', 'x86_64'):
        raise RuntimeError('Prebuilt CleanCAD updates currently support x86-64 Windows and Linux.')
    if os.name == 'nt':
        return 'windows-x86_64'
    if platform.system() == 'Linux':
        return 'linux-x86_64'
    raise RuntimeError('No prebuilt CleanCAD update is available for this platform.')


class ReleaseRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        url = urllib.parse.urlsplit(newurl)
        if url.scheme != 'https' or url.hostname not in (
                'api.github.com', 'github.com', 'release-assets.githubusercontent.com', 'objects.githubusercontent.com'):
            raise RuntimeError('GitHub returned an unexpected download location.')
        result = super().redirect_request(req, fp, code, msg, headers, newurl)
        if result:
            # A signed asset URL needs no credentials. Never forward the private token across hosts.
            result.remove_header('Authorization')
        return result


class GitHub:
    def __init__(self, config):
        self.config = config
        self._token = None
        try:
            import truststore
            context = truststore.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        except ImportError:  # Existing source installs can still use Python's normal verified HTTPS.
            context = ssl.create_default_context()
        self.opener = urllib.request.build_opener(ReleaseRedirect(), urllib.request.HTTPSHandler(context=context))

    def token(self):
        if self._token is not None:
            return self._token
        token = os.environ.get('CLEANCAD_GITHUB_TOKEN') or os.environ.get('GH_TOKEN') or os.environ.get('GITHUB_TOKEN')
        if not token:
            source = self.config.get('source')
            locations = ([source] if source and Path(source).is_dir() else []) + [str(Path.home())]
            for location in locations:
                try:
                    result = subprocess.run(['git', '-C', location, 'credential', 'fill'],
                                            input='protocol=https\nhost=github.com\npath=' + REPOSITORY + '.git\n\n',
                                            text=True, capture_output=True, timeout=30,
                                            env=git_environment(),
                                            creationflags=subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0)
                    if not result.returncode:
                        token = dict(line.split('=', 1) for line in result.stdout.splitlines() if '=' in line).get('password')
                    if token:
                        break
                except (OSError, subprocess.TimeoutExpired):
                    pass
        self._token = token or ''
        return self._token

    def open(self, endpoint, *, binary=False):
        if not endpoint or endpoint.startswith('/') or '..' in endpoint:
            raise RuntimeError('Invalid GitHub endpoint')
        headers = {
            'User-Agent': 'CleanCAD-Updater',
            'Accept': 'application/octet-stream' if binary else 'application/vnd.github+json',
            'X-GitHub-Api-Version': '2022-11-28'}
        token = self.token()
        if token:
            headers['Authorization'] = 'Bearer ' + token
        request = urllib.request.Request(API + endpoint, headers=headers)
        try:
            try:
                return self.opener.open(request, timeout=30)
            except urllib.error.HTTPError as error:
                if error.code != 401 or not token:
                    raise
                # An expired optional credential must not block a public download.
                error.close()
                self._token = ''
                request.remove_header('Authorization')
                return self.opener.open(request, timeout=30)
        except urllib.error.HTTPError as error:
            if error.code == 404:
                raise
            if error.code in (401, 403):
                raise RuntimeError('GitHub denied the update request. Check repository access and API limits, then retry.') from None
            raise RuntimeError('GitHub could not deliver the update. Check your connection and retry.') from None
        except (OSError, urllib.error.URLError):
            raise RuntimeError('Could not reach GitHub. Check your connection, then retry.') from None

    def json(self, endpoint, *, missing=False):
        try:
            with self.open(endpoint) as stream:
                data = stream.read(2 * 1024**2 + 1)
        except urllib.error.HTTPError as error:
            if missing and error.code == 404:
                return None
            raise RuntimeError('GitHub could not find this repository or version. Check repository access and retry.') from None
        if len(data) > 2 * 1024**2:
            raise RuntimeError('GitHub returned too much update metadata.')
        return json.loads(data)

    def release(self, revision):
        data = self.json('releases/tags/build-' + revision, missing=True)
        if data:
            if data.get('draft') or data.get('tag_name') != 'build-' + revision:
                return None
        else:
            # A named stable release can replace the latest automatic build release.
            # Its explicit target must be the requested full commit, never a branch name.
            data = self.json('releases/latest', missing=True)
            if (not isinstance(data, dict) or data.get('draft') or data.get('prerelease')
                    or data.get('target_commitish') != revision
                    or not re.fullmatch(r'v[0-9]+\.[0-9]+\.[0-9]+', data.get('tag_name') or '')):
                return None
        name = 'CleanCAD-' + platform_key() + '.zip'
        return next((a for a in data.get('assets', []) if a.get('name') == name and a.get('state') == 'uploaded'
                     and re.fullmatch(r'sha256:[a-f0-9]{64}', a.get('digest') or '')), None)

    def download(self, asset, destination, progress):
        size = asset.get('size', 0)
        checksum = asset.get('digest', '')
        if not isinstance(size, int) or not 0 < size <= MAX_ARCHIVE or not re.fullmatch(r'sha256:[a-f0-9]{64}', checksum):
            raise RuntimeError('The release has no valid size and SHA-256 digest. Check again after publication completes.')
        asset_id = asset.get('id')
        if not isinstance(asset_id, int) or asset_id <= 0:
            raise RuntimeError('Invalid release asset')
        count, hasher, last = 0, hashlib.sha256(), 0
        try:
            with self.open('releases/assets/' + str(asset_id), binary=True) as stream, Path(destination).open('xb') as out:
                while block := stream.read(1024**2):
                    count += len(block)
                    if count > size:
                        raise RuntimeError('The downloaded update exceeds its published size.')
                    out.write(block)
                    hasher.update(block)
                    if time.monotonic() - last > .5:
                        progress(count, size)
                        last = time.monotonic()
            if count != size or 'sha256:' + hasher.hexdigest() != checksum:
                raise RuntimeError('The downloaded update failed its SHA-256 integrity check. Download it again.')
        except Exception:
            Path(destination).unlink(missing_ok=True)
            raise


def main_revision(api):
    revision = api.json('commits/main')['sha']
    if not re.fullmatch('[a-f0-9]{40}', revision):
        raise RuntimeError('GitHub returned an invalid version.')
    return revision


def check(worker):
    worker.status('checking', 'Checking GitHub for updates…')
    api = GitHub(worker.config)
    revision, current = main_revision(api), worker.config['revision']
    ahead = False
    source = worker.config.get('source')
    if source and Path(source).is_dir():
        try:
            ahead = subprocess.run(['git', '-C', source, 'merge-base', '--is-ancestor', revision, current],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=15,
                                   creationflags=subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0).returncode == 0
        except (OSError, subprocess.TimeoutExpired):
            pass
    if revision == current or ahead:
        worker.status('current', 'CleanCAD is up to date.', revision=revision, current=current)
    elif api.release(revision):
        worker.status('available', 'A tested CleanCAD update is ready to download.', revision=revision, current=current)
    else:
        worker.status('pending', 'A newer version is on GitHub. Its tested download is not published yet; check again shortly.',
                      revision=revision, current=current)


def extract(archive, destination, revision):
    """Validate the complete member list before creating any payload files."""
    destination = Path(destination)
    with zipfile.ZipFile(archive) as zipped:
        entries = zipped.infolist()
        if len(entries) > 30000 or sum(i.file_size for i in entries) > MAX_EXPANDED:
            raise RuntimeError('The update archive is too large.')
        names = set()
        for entry in entries:
            if entry.orig_filename != entry.filename:
                raise RuntimeError('The update archive contains a normalized or truncated filename.')
            name = entry.filename.rstrip('/')
            relative_file(destination, name)
            key = name.casefold()
            mode = entry.external_attr >> 16
            if key in names or (stat.S_IFMT(mode) not in (0, stat.S_IFREG, stat.S_IFDIR)):
                raise RuntimeError('The update archive contains duplicate or unsupported files.')
            names.add(key)
        if shutil.disk_usage(destination.parent).free < sum(i.file_size for i in entries) + 2 * 1024**3:
            raise RuntimeError('Not enough free disk space to unpack this update.')
        destination.mkdir(exist_ok=False)
        for entry in entries:
            path = relative_file(destination, entry.filename.rstrip('/'))
            if entry.is_dir():
                path.mkdir(parents=True, exist_ok=True)
                continue
            path.parent.mkdir(parents=True, exist_ok=True)
            with zipped.open(entry) as source, path.open('xb') as target:
                shutil.copyfileobj(source, target, 1024**2)
            path.chmod(0o755 if (entry.external_attr >> 16) & 0o111 else 0o644)
    manifest = verify_package(destination)
    if manifest.get('revision') != revision or manifest.get('platform') != platform_key() or manifest.get('format') != 1:
        raise RuntimeError('The downloaded package is for a different CleanCAD version or platform.')
    actual = {p.relative_to(destination).as_posix() for p in destination.rglob('*') if p.is_file()}
    if actual != set(manifest['files']) | {'update-manifest.json'}:
        raise RuntimeError('The update contains files outside its verified manifest.')
    return manifest


def prepare(worker):
    revision = worker.request['revision']
    if not re.fullmatch('[a-f0-9]{40}', revision):
        raise RuntimeError('Invalid update version')
    api = GitHub(worker.config)
    worker.status('downloading', 'Finding the tested download…')
    latest = main_revision(api)
    if latest != revision:
        comparison = api.json('compare/' + revision + '...' + latest)
        if comparison.get('status') not in ('ahead', 'identical'):
            raise RuntimeError('The selected update is no longer on main. Check for updates again.')
    asset = api.release(revision)
    if not asset:
        worker.status('pending', 'This version’s tested download is not published yet. Check again shortly.')
        return
    if shutil.disk_usage(worker.root).free < asset.get('size', MAX_ARCHIVE) + MAX_EXPANDED + 2 * 1024**3:
        raise RuntimeError('At least 8 GB of free space is needed to download and unpack the update.')
    archive = worker.root / (worker.request['job'] + '.zip')
    api.download(asset, archive, lambda count, total: worker.status(
        'downloading', f'Downloading CleanCAD: {count // 1024**2} / {total // 1024**2} MB',
        downloaded=count, download_size=total))
    worker.status('verifying', 'Verifying the download and testing its modeling engine…')
    staged = worker.root / 'versions' / (revision + '-' + worker.request['job'])
    staged.parent.mkdir(exist_ok=True)
    try:
        manifest = extract(archive, staged, revision)
        worker.run([staged / manifest['executable'], '--update-worker', '--self-test'], timeout=90,
                   env={'PYTHONPATH': '', 'PYTHONHOME': '', 'CLEANCAD_PYTHONHOME': '',
                        'CLEANCAD_PACKAGE_DIR': str(staged / 'py')})
    finally:
        archive.unlink(missing_ok=True)
    worker.status('ready', 'Update ready. Restart CleanCAD when you are ready.', staged=str(staged),
                  installed_hash=digest(worker.config['executable']))
