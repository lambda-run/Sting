#!/usr/bin/python3
"""Build Debian's OpenSSL curl packages with a lazy default trust directory."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess


def run(*args, **kwargs):
    subprocess.run(args, check=True, **kwargs)


lock = json.loads(Path('/build/runtime.lock.json').read_text())['guestCurl']
version = lock['version']
source = Path('/build/source')
source.mkdir()
Path('/etc/apt/sources.list.d/curl-source.sources').write_text(
    'Types: deb-src\nURIs: ' + lock['sourceRepository'] +
    '\nSuites: ' + ' '.join(lock['sourceSuites']) +
    '\nComponents: main\nSigned-By: /usr/share/keyrings/debian-archive-keyring.gpg\n\n' +
    'Types: deb-src\nURIs: ' + lock['securityRepository'] +
    '\nSuites: ' + lock['securitySuite'] +
    '\nComponents: main\nSigned-By: /usr/share/keyrings/debian-archive-keyring.gpg\n')
run('apt-get', 'update')
# APT authenticates Sources against Debian archive InRelease and verifies every
# downloaded source artifact. The independent lock hashes also reject drift.
run('apt-get', 'source', '--download-only', '--only-source', 'curl=' + version, cwd=source)
for name, expected in lock['sourceSha256'].items():
    actual = hashlib.sha256((source / name).read_bytes()).hexdigest()
    if actual != expected:
        raise SystemExit('Pinned Debian curl source mismatch: ' + name)
run('dpkg-source', '-x', 'curl_' + version + '.dsc', 'curl', cwd=source)
tree = source / 'curl'
rules = tree / 'debian/rules'
original = rules.read_text()
before = '--with-ca-bundle=/etc/ssl/certs/ca-certificates.crt'
if original.count(before) != 1:
    raise SystemExit('Pinned Debian curl OpenSSL configure rule drift')
rules.write_text(original.replace(before, '--without-ca-bundle'))
# Keep the complete Debian build dependency set and packaging rules. nocheck
# avoids running upstream tests in this image build, not disabling features.
run('apt-get', 'build-dep', '-y', '--no-install-recommends', '--only-source', 'curl=' + version)
run('dpkg-buildpackage', '-b', '-uc', '-us', cwd=tree,
    env=__import__('os').environ | {'DEB_BUILD_OPTIONS': 'nocheck parallel=4', 'DEB_BUILD_PROFILES': 'nocheck'})
out = Path('/build/output')
out.mkdir()
for package in ('curl', 'libcurl4'):
    name = package + '_' + version + '_amd64.deb'
    shutil.copy2(source / name, out / name)
provenance = out / 'provenance'
provenance.mkdir()
shutil.copy2('/build/runtime.lock.json', provenance / 'runtime.lock.json')
shutil.copy2(source / ('curl_' + version + '.dsc'), provenance)
(provenance / 'debian.rules.original').write_text(original)
shutil.copy2(rules, provenance / 'debian.rules')
for pattern in ('*.buildinfo', '*.changes'):
    for item in source.glob(pattern):
        shutil.copy2(item, provenance / item.name)
for item in Path('/var/lib/apt/lists').glob('*InRelease'):
    shutil.copy2(item, provenance / item.name)
with (provenance / 'authenticated-sources.txt').open('w') as handle:
    run('apt-cache', 'showsrc', '--only-source', 'curl', stdout=handle)
(provenance / 'packages.sha256').write_text(''.join(
    hashlib.sha256(item.read_bytes()).hexdigest() + '  ' + item.name + '\n'
    for item in sorted(out.glob('*.deb'))))
