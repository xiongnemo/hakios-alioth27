"""Stage two stock, data-only 24B119 notification sources for kept_notify."""
import hashlib
import plistlib
import shutil
import sys
from pathlib import Path

# SHA-256 over sorted (relative name, NUL, binary file digest) records.
# No host metadata, files from another build, or synthesized permissions.
BUNDLES = {
    'com.apple.Passbook': 'e084afc302f161c492bcb16255baf07735913edf913d217350ee56bd2924d65d',
    'com.apple.PassbookUIService': 'ae7aa5dfeea683d93f4843c0c69c5bb9aa2f5fa4fba51b8219c5912abe62a250',
}


def digest(bundle):
    if bundle.is_symlink() or not bundle.is_dir():
        raise ValueError('missing or linked source')
    sha = hashlib.sha256()
    for path in sorted(bundle.rglob('*')):
        if path.is_symlink() or not (path.is_dir() or path.is_file()):
            raise ValueError('linked or special resource')
        if path.is_file():
            sha.update(path.relative_to(bundle).as_posix().encode() + b'\0' + hashlib.sha256(path.read_bytes()).digest())
    return sha.hexdigest()


def stage(root, out):
    lib = root / 'System/Library'
    version = lib / 'CoreServices/SystemVersion.plist'
    if version.is_symlink() or plistlib.loads(version.read_bytes()).get('ProductBuildVersion') != '24B119':
        raise ValueError('wrong system build')
    sources = []
    for ident, expected in BUNDLES.items():
        bundle = lib / 'UserNotifications/Bundles' / (ident + '.bundle')
        if bundle.resolve() != root.resolve() / bundle.relative_to(root) or digest(bundle) != expected:
            raise ValueError('unexpected notification source files')
        info = plistlib.loads((bundle / 'Info.plist').read_bytes())
        if info.get('CFBundleIdentifier') != ident or info.get('CFBundlePackageType') != 'BNDL' or (bundle / ident).exists():
            raise ValueError('expected a matching data bundle')
        sources.append((bundle, expected))
    out.mkdir()
    shutil.copyfile(version, out / version.name)
    for bundle, expected in sources:
        target = shutil.copytree(bundle, out / bundle.name, symlinks=True)
        if digest(target) != expected:
            raise ValueError('incomplete staging')
    for path in [out, *out.rglob('*')]:
        path.chmod(0o755 if path.is_dir() else 0o644)


if __name__ == '__main__':
    stage(Path(sys.argv[1]), Path(sys.argv[2]))
