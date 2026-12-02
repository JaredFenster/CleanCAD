"""Prebuilt update trust, extraction and rollback boundaries (no network)."""
import hashlib
import io
import json
import os
from pathlib import Path
import stat
import subprocess
import urllib.request
import zipfile

import pytest
from cleancad import _release_updates as r, _updater as u

REVISION = 'a' * 40


def archive(path, extra=None, revision=REVISION, platform=None):
    files = {'cleancad.exe' if os.name == 'nt' else 'cleancad': b'application', 'py/cleancad/__init__.py': b'package'}
    files.update(extra or {})
    manifest = dict(format=1, revision=revision, platform=platform or r.platform_key(), executable=next(iter(files)),
                    files={name: hashlib.sha256(data).hexdigest() for name, data in files.items()})
    with zipfile.ZipFile(path, 'w') as zipped:
        for name, data in files.items():
            info = zipfile.ZipInfo('placeholder')
            info.filename = name  # Keep deliberately bad separators even on Windows.
            zipped.writestr(info, data)
        zipped.writestr('update-manifest.json', json.dumps(manifest))
    return path


def worker(tmp_path):
    executable = tmp_path / 'old.exe'
    executable.write_bytes(b'old')
    root = tmp_path / 'updates'
    return u.Worker(dict(operation='prepare', job='one', root=str(root), status=str(root / 'status.json'),
                         revision=REVISION, config=dict(revision='b' * 40, executable=str(executable), source='')))


def test_verified_archive_and_executable_permissions(tmp_path):
    path = archive(tmp_path / 'a.zip')
    result = r.extract(path, tmp_path / 'payload', REVISION)
    assert result['revision'] == REVISION
    assert u.verify_package(tmp_path / 'payload')['files'] == result['files']


@pytest.mark.parametrize('name', ['../escape', '/absolute', 'C:/escape', 'file:stream', 'dir\\file', 'a/../../escape'])
def test_bad_archive_names_write_no_payload(tmp_path, name):
    path = archive(tmp_path / 'bad.zip', {name: b'bad'})
    with pytest.raises(RuntimeError):
        r.extract(path, tmp_path / 'payload', REVISION)
    assert not (tmp_path / 'payload').exists()


def test_symlinks_and_case_collisions_rejected_before_extraction(tmp_path):
    for mode in ('symlink', 'duplicate'):
        path = archive(tmp_path / (mode + '.zip'))
        with zipfile.ZipFile(path, 'a') as zipped:
            if mode == 'symlink':
                info = zipfile.ZipInfo('link')
                info.external_attr = (stat.S_IFLNK | 0o777) << 16
                zipped.writestr(info, '../outside')
            else:
                zipped.writestr('PY/CLEANCAD/__INIT__.PY', b'collision')
        with pytest.raises(RuntimeError, match='duplicate or unsupported'):
            r.extract(path, tmp_path / mode, REVISION)
        assert not (tmp_path / mode).exists()


@pytest.mark.parametrize('revision,platform', [('b' * 40, None), (REVISION, 'wrong-platform')])
def test_wrong_version_or_platform_cannot_be_ready(tmp_path, revision, platform):
    path = archive(tmp_path / 'a.zip', revision=revision, platform=platform)
    with pytest.raises(RuntimeError, match='different'):
        r.extract(path, tmp_path / 'payload', REVISION)


def test_unlisted_files_rejected(tmp_path):
    path = archive(tmp_path / 'a.zip')
    with zipfile.ZipFile(path, 'a') as zipped:
        zipped.writestr('extra.dll', b'unlisted')
    with pytest.raises(RuntimeError, match='outside its verified manifest'):
        r.extract(path, tmp_path / 'payload', REVISION)


def test_redirect_drops_credentials_and_rejects_untrusted_host():
    req = urllib.request.Request(r.API + 'releases/assets/1', headers={'Authorization': 'Bearer private'})
    redirect = r.ReleaseRedirect()
    result = redirect.redirect_request(req, None, 302, '', {}, 'https://release-assets.githubusercontent.com/file?signature=test')
    assert not result.has_header('Authorization')
    for url in ('http://github.com/file', 'https://evil.invalid/file', 'https://github.com.evil.invalid/file'):
        with pytest.raises(RuntimeError, match='unexpected'):
            redirect.redirect_request(req, None, 302, '', {}, url)


def test_portable_credentials_use_global_helper_after_missing_checkout(tmp_path, monkeypatch):
    for key in ('CLEANCAD_GITHUB_TOKEN', 'GH_TOKEN', 'GITHUB_TOKEN'):
        monkeypatch.delenv(key, raising=False)
    calls = []
    def git(command, **kwargs):
        calls.append(command)
        assert kwargs['env']['GIT_TERMINAL_PROMPT'] == '0'
        return subprocess.CompletedProcess(command, 1 if len(calls) == 1 else 0,
                                           '' if len(calls) == 1 else 'password=test-only-token\n', '')
    monkeypatch.setattr(r.subprocess, 'run', git)
    assert r.GitHub({'source': str(tmp_path)}).token() == 'test-only-token'
    assert calls[1] == ['git', '-C', str(Path.home()), 'credential', 'fill']


def test_missing_credentials_never_launch_inherited_askpass(tmp_path, monkeypatch):
    for key in ('CLEANCAD_GITHUB_TOKEN', 'GH_TOKEN', 'GITHUB_TOKEN', 'GIT_CONFIG_COUNT', 'GIT_CONFIG_PARAMETERS'):
        monkeypatch.delenv(key, raising=False)
    marker = tmp_path / 'unexpected-prompt'
    askpass = tmp_path / 'askpass.sh'
    askpass.write_text('#!/bin/sh\nprintf invoked > "' + marker.as_posix() + '"\nexit 1\n')
    askpass.chmod(0o755)
    config = tmp_path / 'gitconfig'
    config.write_text('[core]\n\taskPass = ' + askpass.as_posix() + '\n')
    monkeypatch.setenv('GIT_CONFIG_NOSYSTEM', '1')
    monkeypatch.setenv('GIT_CONFIG_GLOBAL', str(config))
    monkeypatch.setenv('GIT_ASKPASS', str(askpass))
    monkeypatch.setenv('SSH_ASKPASS', str(askpass))
    assert r.GitHub({'source': str(tmp_path)}).token() == ''
    assert not marker.exists(), 'A background update launched an interactive credential prompt'


@pytest.mark.parametrize('token', ['', 'test-only-token'])
def test_public_requests_allow_anonymous_access_and_optional_credentials(monkeypatch, token):
    api = r.GitHub({})
    monkeypatch.setattr(api, 'token', lambda: token)
    requests = []
    def open_request(request, timeout):
        requests.append(request)
        return io.BytesIO(b'{}')
    monkeypatch.setattr(api.opener, 'open', open_request)
    assert api.json('commits/main') == {}
    assert requests[0].get_header('Authorization') == ('Bearer ' + token if token else None)


def test_missing_git_does_not_block_public_updates(monkeypatch):
    for key in ('CLEANCAD_GITHUB_TOKEN', 'GH_TOKEN', 'GITHUB_TOKEN'):
        monkeypatch.delenv(key, raising=False)
    calls = []
    def missing_git(*args, **kwargs):
        calls.append(args)
        raise FileNotFoundError('git')
    monkeypatch.setattr(r.subprocess, 'run', missing_git)
    api = r.GitHub({})
    assert api.token() == ''
    assert api.token() == ''
    assert len(calls) == 1


def test_expired_optional_credential_retries_anonymously(monkeypatch):
    import urllib.error
    api = r.GitHub({})
    api._token = 'expired-test-credential'
    authorizations = []
    def respond(request, **kwargs):
        authorizations.append(request.get_header('Authorization'))
        if len(authorizations) == 1:
            raise urllib.error.HTTPError(request.full_url, 401, 'Unauthorized', {}, io.BytesIO())
        return io.BytesIO(b'{}')
    monkeypatch.setattr(api.opener, 'open', respond)
    assert api.json('commits/main') == {}
    assert api.json('commits/main') == {}
    assert authorizations == ['Bearer expired-test-credential', None, None]


def test_download_hash_size_and_progress(tmp_path, monkeypatch):
    api = r.GitHub({})
    data = b'x' * (1024**2 + 3)
    monkeypatch.setattr(api, 'open', lambda *a, **kw: io.BytesIO(data))
    asset = dict(id=1, size=len(data), digest='sha256:' + hashlib.sha256(data).hexdigest())
    seen = []
    api.download(asset, tmp_path / 'good.zip', lambda *args: seen.append(args))
    assert seen and (tmp_path / 'good.zip').read_bytes() == data
    for wrong in (dict(asset, digest='sha256:' + '0' * 64), dict(asset, size=2), dict(asset, size=len(data) + 1)):
        with pytest.raises(RuntimeError):
            api.download(wrong, tmp_path / 'bad.zip', lambda *args: None)
        assert not (tmp_path / 'bad.zip').exists()


def release_asset():
    return dict(id=17, name='CleanCAD-' + r.platform_key() + '.zip', state='uploaded',
                size=123, digest='sha256:' + 'a' * 64)


def test_automatic_build_release_keeps_direct_lookup(monkeypatch):
    api = r.GitHub({})
    asset = release_asset()
    def response(endpoint, **kwargs):
        assert endpoint == 'releases/tags/build-' + REVISION
        return dict(tag_name='build-' + REVISION, assets=[asset])
    monkeypatch.setattr(api, 'json', response)
    assert api.release(REVISION) == asset


def test_named_stable_release_requires_the_exact_requested_commit(monkeypatch):
    api = r.GitHub({})
    asset = release_asset()
    calls = []
    def response(endpoint, **kwargs):
        calls.append(endpoint)
        return None if endpoint.startswith('releases/tags/') else dict(
            tag_name='v1.0.0', target_commitish=REVISION, draft=False, prerelease=False, assets=[asset])
    monkeypatch.setattr(api, 'json', response)
    assert api.release(REVISION) == asset
    assert calls == ['releases/tags/build-' + REVISION, 'releases/latest']


@pytest.mark.parametrize('changes', [
    {'target_commitish': 'main'}, {'target_commitish': 'b' * 40},
    {'draft': True}, {'prerelease': True}, {'tag_name': 'v1.0.0-rc1'},
    {'tag_name': 'unversioned'}, {'assets': []},
])
def test_other_or_unpublished_named_releases_are_not_updates(monkeypatch, changes):
    api = r.GitHub({})
    release = dict(tag_name='v1.0.0', target_commitish=REVISION, draft=False,
                   prerelease=False, assets=[release_asset()])
    release.update(changes)
    monkeypatch.setattr(api, 'json', lambda endpoint, **kw: None if endpoint.startswith('releases/tags/') else release)
    assert api.release(REVISION) is None


def test_no_published_release_stays_pending(monkeypatch):
    api = r.GitHub({})
    monkeypatch.setattr(api, 'json', lambda *args, **kwargs: None)
    assert api.release(REVISION) is None


def test_check_waits_for_tested_release_and_never_builds(tmp_path, monkeypatch):
    w = worker(tmp_path)
    monkeypatch.setattr(r.GitHub, 'json', lambda *a, **kw: {'sha': REVISION})
    monkeypatch.setattr(r.GitHub, 'release', lambda *a: None)
    w.check()
    assert w.state['state'] == 'pending'
    w.prepare()
    assert w.state['state'] == 'pending' and not (w.root / 'source').exists()
    monkeypatch.setattr(r.GitHub, 'release', lambda *a: {'id': 1})
    w.check()
    assert w.state['state'] == 'available'
    w.config['revision'] = REVISION
    w.check()
    assert w.state['state'] == 'current'


def test_prebuilt_ready_only_after_hashes_and_self_test(tmp_path, monkeypatch):
    w = worker(tmp_path)
    path = archive(tmp_path / 'release.zip')
    monkeypatch.setattr(r, 'main_revision', lambda api: REVISION)
    monkeypatch.setattr(r.GitHub, 'release', lambda *a: dict(size=path.stat().st_size))
    monkeypatch.setattr(r.GitHub, 'download', lambda self, asset, target, progress: target.write_bytes(path.read_bytes()))
    seen = []
    monkeypatch.setattr(w, 'run', lambda args, **kw: seen.append((args, w.state['state'])))
    w.prepare()
    assert seen and seen[0][1] == 'verifying' and '--self-test' in seen[0][0]
    assert w.state['state'] == 'ready'
    assert not (w.root / 'source').exists() and Path(w.config['executable']).read_bytes() == b'old'


def test_self_test_failure_keeps_old_version(tmp_path, monkeypatch):
    w = worker(tmp_path)
    path = archive(tmp_path / 'release.zip')
    monkeypatch.setattr(r, 'main_revision', lambda api: REVISION)
    monkeypatch.setattr(r.GitHub, 'release', lambda *a: dict(size=path.stat().st_size))
    monkeypatch.setattr(r.GitHub, 'download', lambda self, asset, target, progress: target.write_bytes(path.read_bytes()))
    def fail(*a, **kw):
        raise RuntimeError('modeling failed')
    monkeypatch.setattr(w, 'run', fail)
    with pytest.raises(RuntimeError, match='modeling failed'):
        w.prepare()
    assert w.state['state'] != 'ready' and Path(w.config['executable']).read_bytes() == b'old'


def test_install_removes_only_previously_owned_files_and_records_manifest(tmp_path):
    first = tmp_path / 'first'
    r.extract(archive(tmp_path / 'first.zip', {'old.dll': b'obsolete'}), first, REVISION)
    target = tmp_path / 'installed'
    target.mkdir()
    u.install(first, target, tmp_path / 'backup-one')
    (target / 'personal.ccd').write_bytes(b'keep')
    second = tmp_path / 'second'
    r.extract(archive(tmp_path / 'second.zip'), second, REVISION)
    u.install(second, target, tmp_path / 'backup-two')
    assert not (target / 'old.dll').exists()
    assert (tmp_path / 'backup-two/old.dll').read_bytes() == b'obsolete'
    assert (target / 'personal.ccd').read_bytes() == b'keep'
    assert u.verify_package(target)['revision'] == REVISION
