#!/usr/bin/env python3
"""Combine the built private frontend with an owner-local GPU Check IPA."""
import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import shutil
import zipfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("gpu_ipa", type=Path)
parser.add_argument("metal_build", type=Path)
parser.add_argument("output", type=Path)
parser.add_argument("--vulkan", type=Path, required=True,
                    help="built shared-memory MappleVulkan framework executable")
parser.add_argument("--android-linker", type=Path, required=True,
                    help="matching Android linker executable with native-page JIT support")
parser.add_argument("--gralloc-extra", type=Path, required=True,
                    help="owner-local authentic libgralloc_extra.so from the matching ROM")
parser.add_argument("--mtk-utils", type=Path, required=True,
                    help="owner-local authentic libPVRMtkutils.so from the matching ROM")
parser.add_argument("--system-bundle", action="store_true",
                    help="stage the MPVRDevice discovery bundle instead of the private checks")
args = parser.parse_args()
if args.output.exists():
    parser.error("output must be a new directory")
if not args.vulkan.is_file():
    parser.error("--vulkan must name the built shared-memory ICD executable")
for label, path in (("--android-linker", args.android_linker),
                    ("--gralloc-extra", args.gralloc_extra), ("--mtk-utils", args.mtk_utils)):
    if not path.is_file():
        parser.error(f"{label} must name a matching local dependency")
files = ("libMapplePVRMetal.dylib",) if args.system_bundle else (
    "libMapplePVRMetal.dylib", "metal-surface-check", "surface-reuse-check", "clear-upload-check", "framebuffer-fetch-check", "framebuffer-fetch.metallib", "run-metal-check", "check.metallib", "pvr-coreanimation-check", "metal-trial")
for name in (*files, "MappleCompat"):
    if not (args.metal_build / name).is_file():
        parser.error(f"missing built input: {name}")
with zipfile.ZipFile(args.gpu_ipa) as archive:
    prefix = "Payload/GPUCheck.app/"
    entries = []
    for member in archive.infolist():
        if not member.filename.startswith(prefix) or member.is_dir():
            continue
        relative = PurePosixPath(member.filename[len(prefix):])
        if relative.is_absolute() or ".." in relative.parts:
            parser.error("unsafe archive member")
        if relative.parts[0] not in ("Android", "Frameworks"):
            continue
        if relative.parts[0] == "Frameworks" and relative.parts[1] not in (
                "MappleVulkan.framework", "MappleCompat.framework", "MappleAndroidLinker.framework"):
            continue
        entries.append((member, relative))
    required = {"Android/vendor/build.prop", "Frameworks/MappleVulkan.framework/MappleVulkan",
                "Frameworks/MappleCompat.framework/MappleCompat",
                "Frameworks/MappleAndroidLinker.framework/q.so"}
    if not required.issubset({str(relative) for _, relative in entries}):
        parser.error("IPA does not contain the expected graphics dependencies")
    args.output.mkdir(parents=True)
    for member, relative in entries:
        destination = args.output / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_bytes(archive.read(member))
        destination.chmod(0o755 if relative.parts[0] == "Frameworks" else 0o644)
for name in files:
    destination = "MapplePVRMetal" if args.system_bundle and name == "libMapplePVRMetal.dylib" else name
    shutil.copy2(args.metal_build / name, args.output / destination)
shutil.copy2(args.vulkan, args.output / "Frameworks/MappleVulkan.framework/MappleVulkan")
shutil.copy2(args.metal_build / "MappleCompat", args.output / "Frameworks/MappleCompat.framework/MappleCompat")
shutil.copy2(args.android_linker, args.output / "Frameworks/MappleAndroidLinker.framework/q.so")
(args.output / "Frameworks/MappleAndroidLinker.framework/q.so").chmod(0o755)
(args.output / "NativeGralloc").mkdir()
for source, name in ((args.gralloc_extra, "libgralloc_extra.so"), (args.mtk_utils, "libPVRMtkutils.so")):
    destination = args.output / "NativeGralloc" / name
    shutil.copy2(source, destination)
    destination.chmod(0o755)

shutil.copy2(Path(__file__).with_name("Info.plist"), args.output / "Info.plist")
digests = {str(path.relative_to(args.output)): hashlib.sha256(path.read_bytes()).hexdigest()
           for path in sorted(args.output.rglob("*")) if path.is_file()}
(args.output / "SHA256.json").write_text(json.dumps(digests, indent=2) + "\n")
print(f"Prepared {len(digests)} files in {args.output}")
