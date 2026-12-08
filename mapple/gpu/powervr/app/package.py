#!/usr/bin/env python3
"""Build a self-contained, private iOS development app for the devonn PowerVR."""
import argparse
import fnmatch
import hashlib
from pathlib import Path
import plistlib
import shutil
import subprocess
import tempfile
import zipfile


HERE = Path(__file__).resolve().parent
PVR = HERE.parent
REPO = PVR.parents[2]
G54_SERVICE = '059f492165fcc5445902e0d3cb65a7564363364c7515b2e2dfa2438a1a27e937'
DEVONN_PROPERTIES = 'abfdc94d8c3b24304f12975208ac24bd4543b21802a79f731121a91b555d8401'


def run(*args, **kw):
    subprocess.run(args, check=True, **kw)


def copy_checked(source, dest, expected):
    if hashlib.sha256(source.read_bytes()).hexdigest() != expected:
        raise ValueError(f'Unexpected file digest for {source}')
    dest.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, dest)
    dest.chmod(0o644)


def save_plist(path, values):
    with path.open('wb') as stream:
        plistlib.dump(values, stream)


def install_framework(folder, name, executable, source, bundle_id):
    package = folder / (name + '.framework')
    package.mkdir()
    target = package / executable
    shutil.copyfile(source, target)
    target.chmod(0o755)
    save_plist(package / 'Info.plist', {
        'CFBundleIdentifier': bundle_id + '.' + name, 'CFBundleExecutable': executable,
        'CFBundleName': name, 'CFBundlePackageType': 'FMWK', 'CFBundleVersion': '1',
        'CFBundleShortVersionString': '1.0', 'CFBundleInfoDictionaryVersion': '6.0',
        'CFBundleSupportedPlatforms': ['iPhoneOS'], 'MinimumOSVersion': '16.0'
    })
    run('install_name_tool', '-id', '@rpath/' + package.name + '/' + executable, target)
    return target


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--android-root', required=True, type=Path, help='devonn vendor libraries and the existing Android compatibility system libraries')
    parser.add_argument('--vendor-properties', type=Path, help='original devonn vendor/build.prop if separate from --android-root')
    parser.add_argument('--verified-g54-root', required=True, type=Path, help='root produced by prepare-oem-userspace.py')
    parser.add_argument('--runtime', required=True, type=Path, help='build-bundle.sh iphoneos output with Frameworks and word-check.metallib')
    parser.add_argument('--compat-build', required=True, type=Path, help='iPhoneOS android-compat build with q.so, libandroid-compat.dylib and libvulkan_pvr.dylib')
    parser.add_argument('--bundle-id', default='org.openmapple.GPUCheck')
    parser.add_argument('--identity', default='-', help='signing identity from the developer account; default is an ad-hoc local artifact')
    parser.add_argument('--profile', type=Path, help='matching ordinary iOS development provisioning profile')
    parser.add_argument('--ipa', type=Path, help='also create a private installation archive at a new .ipa path')
    parser.add_argument('output', type=Path, help='new GPUCheck.app destination')
    args = parser.parse_args()
    dest = args.output.resolve()
    if dest.exists() or dest.suffix != '.app':
        parser.error('Choose a new .app output path.')
    if args.ipa and (args.ipa.exists() or args.ipa.suffix != '.ipa' or not args.ipa.parent.is_dir()):
        parser.error('Choose a new .ipa file in an existing directory.')
    if (args.profile is None) != (args.identity == '-'):
        parser.error('A device development build requires both a signing identity and its matching profile.')
    with tempfile.TemporaryDirectory(dir=dest.parent) as temp:
        work = Path(temp)
        app = work / dest.name
        frameworks = app / 'Frameworks'
        frameworks.mkdir(parents=True)
        android = app / 'Android'
        for line in (HERE/'devonn-files.sha256').read_text().splitlines():
            digest, relative = line.split()
            local = relative.replace('/mt6855/', '/')
            copy_checked(args.android_root/relative, android/local, digest)
        service = 'vendor/lib64/mt6855/libsrv_um.so'
        copy_checked(args.verified_g54_root/service, android/'vendor/lib64/libsrv_um.so', G54_SERVICE)
        copy_checked(args.vendor_properties or args.android_root/'vendor/build.prop', android/'vendor/build.prop', DEVONN_PROPERTIES)
        shutil.copyfile(args.runtime/'word-check.metallib', app/'word-check.metallib')
        renderer = frameworks/'MapplePVRRenderer.framework'
        shutil.copytree(args.runtime/'Frameworks'/renderer.name, renderer)
        install_framework(frameworks, 'MappleCompat', 'MappleCompat', args.compat_build/'libandroid-compat.dylib', args.bundle_id)
        install_framework(frameworks, 'MappleAndroidLinker', 'q.so', args.compat_build/'q.so', args.bundle_id)
        driver = install_framework(frameworks, 'MappleVulkan', 'MappleVulkan', args.compat_build/'libvulkan_pvr.dylib', args.bundle_id)
        run('install_name_tool', '-change', '@rpath/libandroid-compat.dylib', '@rpath/MappleCompat.framework/MappleCompat', driver)
        for image in (renderer/'MapplePVRRenderer', driver, frameworks/'MappleCompat.framework/MappleCompat',
                      frameworks/'MappleAndroidLinker.framework/q.so'):
            for entry in subprocess.check_output(['otool', '-L', image], text=True).splitlines()[1:]:
                dep = entry.strip().split(' (compatibility')[0]
                if not dep.startswith(('@rpath/Mapple', '/usr/lib/', '/System/Library/Frameworks/')):
                    raise ValueError(f'External library path in {image.name}: {dep}')
        for stage in ['frag','vert']:
            run('glslc', '--target-env=vulkan1.0', '-O', '-mfmt=c', PVR/f'vulkan-pixel.{stage}', '-o', work/f'{stage}.inc')
        cc = ['xcrun', '--sdk', 'iphoneos', 'clang', '-target', 'arm64-apple-ios16.0', '-Os', '-Wall', '-Wextra', '-Werror']
        run(*cc, '-DMPVR_PIXEL_CHECK_LIBRARY', '-I'+str(REPO/'external/mesa/include'), '-I'+str(work),
            '-c', PVR/'vulkan-pixel-check.c', '-o', work/'triangle.o')
        run(*cc, '-fobjc-arc', '-fblocks', '-Wno-unused-parameter', HERE/'GPUCheck.m', work/'triangle.o',
            '-framework', 'UIKit', '-framework', 'QuartzCore', '-framework', 'CoreGraphics', '-framework', 'Foundation',
            '-framework', 'IOSurface', '-Wl,-rpath,@executable_path/Frameworks', '-o', app/'GPUCheck')
        save_plist(app/'Info.plist', {
            'CFBundleIdentifier': args.bundle_id, 'CFBundleDisplayName': 'GPU Check', 'CFBundleName': 'GPU Check',
            'CFBundleExecutable': 'GPUCheck', 'CFBundleVersion': '1', 'CFBundleShortVersionString': '1.0',
            'CFBundlePackageType': 'APPL', 'CFBundleInfoDictionaryVersion': '6.0', 'MinimumOSVersion': '16.0',
            'CFBundleSupportedPlatforms': ['iPhoneOS'], 'LSRequiresIPhoneOS': True, 'UIDeviceFamily': [1, 2],
            'UILaunchScreen': {}, 'UISupportedInterfaceOrientations': ['UIInterfaceOrientationPortrait']
        })
        signing_args = []
        if args.profile:
            profile = plistlib.loads(subprocess.check_output(['security', 'cms', '-D', '-i', args.profile]))
            team = profile['TeamIdentifier'][0]
            prefix = profile['ApplicationIdentifierPrefix'][0]
            app_id = prefix + '.' + args.bundle_id
            if not fnmatch.fnmatchcase(app_id, profile['Entitlements']['application-identifier']):
                parser.error('The provisioning profile does not cover the chosen app identifier.')
            save_plist(work/'entitlements.plist', {'application-identifier': app_id, 'com.apple.developer.team-identifier': team})
            shutil.copyfile(args.profile, app/'embedded.mobileprovision')
            signing_args = ['--entitlements', work/'entitlements.plist']
        for framework in sorted(frameworks.iterdir()):
            run('codesign', '--force', '--sign', args.identity, framework)
            run('codesign', '--verify', '--strict', framework)
        run('codesign', '--force', '--sign', args.identity, *signing_args, app)
        run('codesign', '--verify', '--deep', '--strict', app)
        if args.ipa:
            with tempfile.NamedTemporaryFile(dir=args.ipa.parent, suffix='.ipa') as stream:
                with zipfile.ZipFile(stream, 'w', compression=zipfile.ZIP_DEFLATED) as archive:
                    for entry in sorted(app.rglob('*')):
                        if entry.is_symlink():
                            raise ValueError(f'Unexpected symlink in the app bundle: {entry}')
                        if entry.is_file():
                            archive.write(entry, Path('Payload') / app.name / entry.relative_to(app))
                stream.flush()
                args.ipa.hardlink_to(stream.name)
        if dest.exists():
            raise FileExistsError(dest)
        app.rename(dest)
    print(dest)


if __name__ == '__main__':
    main()
