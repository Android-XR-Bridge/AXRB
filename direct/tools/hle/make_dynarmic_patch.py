"""Regenerates direct/patches/dynarmic-z-fast-paths.patch from the working tree
in third_party/dynarmic: the difference to the pinned Dynarmic with the earlier
patches applied. Then checks that the pinned sources plus all patches reproduce
the working tree. Run it after changing Dynarmic, and scripts/build/direct_deps.ps1
afterwards (it records which patches the tree was made from).

The patches that apply after it stay as they are: their changes are taken out of
the tree's copy first, and everything else goes to z-fast-paths. These are
dynarmic-zz-lone-jump.patch, and last dynarmic-arm64-host.patch, the arm64 host
backend (Apple Silicon Macs). After changing what one of them holds, name it
(`zz-lone-jump`, `arm64-host`): it then takes all that the others lack.

usage: make_dynarmic_patch.py [zz-lone-jump | arm64-host]
"""
import pathlib
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[3]
TREE = ROOT / "third_party" / "dynarmic"
PATCHES = ROOT / "direct" / "patches"
LAST = PATCHES / "dynarmic-arm64-host.patch"
if sys.argv[1:] not in ([], ["zz-lone-jump"], ["arm64-host"]):
    sys.exit(__doc__)
NEW = PATCHES / f"dynarmic-{(sys.argv[1:] or ['z-fast-paths'])[0]}.patch"


def git(cwd, *args, check=True, capture=False):
    result = subprocess.run(["git", "-C", str(cwd), "-c", "core.autocrlf=false", *args], capture_output=capture, text=False)
    if check and result.returncode:
        sys.exit(f"git {' '.join(args)} failed in {cwd}: {result.stderr.decode(errors='replace') if result.stderr else ''}")
    return result


def remove(path):
    if path.exists():
        shutil.rmtree(path, onerror=lambda f, p, e: (pathlib.Path(p).chmod(0o700), f(p)))


def fresh(name):
    """A copy of the pinned sources (the working tree with its changes undone)."""
    target = ROOT / "build" / name
    remove(target)
    shutil.copytree(TREE, target, ignore=shutil.ignore_patterns(".axrb-patches"))
    git(target, "checkout", "--", ".")
    # Files that are new in the working tree belong in the patch, not under it.
    git(target, "clean", "-fdq")
    return target


def all_patches():
    """In the order scripts/build/direct_deps.ps1 applies them."""
    return sorted({*PATCHES.glob("dynarmic-*.patch"), NEW}, key=lambda p: (p == LAST, p.name))


def earlier_patches():
    return all_patches()[:all_patches().index(NEW)]


def later_patches():
    return all_patches()[all_patches().index(NEW) + 1:]


def normalized(path):
    return path.read_bytes().replace(b"\r\n", b"\n")


base = fresh("dynarmic-base")
for patch in earlier_patches():
    git(base, "apply", "--ignore-whitespace", str(patch))
git(base, "add", "-A")
git(base, "-c", "user.name=axrb", "-c", "user.email=axrb@localhost", "commit", "-q", "-m", "base")

# What the new patch leads to: the tree, without the patches that come after it.
wanted = TREE
if later_patches():
    wanted = ROOT / "build" / "dynarmic-wanted"
    remove(wanted)
    shutil.copytree(TREE, wanted, ignore=shutil.ignore_patterns(".axrb-patches"))
for patch in reversed(later_patches()):
    result = git(wanted, "apply", "--reverse", "--ignore-whitespace", str(patch), check=False, capture=True)
    if result.returncode:
        remove(base)
        remove(wanted)
        name = patch.stem.removeprefix("dynarmic-")
        sys.exit(f"The tree changed where {patch.name} did. Put it there: make_dynarmic_patch.py {name}\n{result.stderr.decode(errors='replace')[:600]}")

changed = 0
for source in (wanted / "src").rglob("*"):
    if not source.is_file():
        continue
    target = base / source.relative_to(wanted)
    if target.exists() and normalized(target) == normalized(source):
        continue
    data = source.read_bytes()
    # Keep the base file's line endings so the patch holds only real changes.
    if target.exists():
        crlf = b"\r\n" in target.read_bytes()
        data = data.replace(b"\r\n", b"\n")
        if crlf:
            data = data.replace(b"\n", b"\r\n")
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_bytes(data)
    changed += 1
git(base, "add", "-A")
diff = git(base, "diff", "--cached", "--no-color", capture=True).stdout
NEW.write_bytes(diff.replace(b"\r\n", b"\n"))
print(f"{NEW.name}: {changed} files, {len(diff)} bytes")

# Verification: pinned + every patch == working tree.
check = fresh("dynarmic-verify")
for patch in all_patches():
    result = git(check, "apply", "--ignore-whitespace", str(patch), check=False, capture=True)
    if result.returncode:
        sys.exit(f"{patch.name} does not apply: {result.stderr.decode(errors='replace')[:600]}")
different = []
for source in (TREE / "src").rglob("*"):
    if source.is_file():
        other = check / source.relative_to(TREE)
        if not other.exists() or normalized(other) != normalized(source):
            different.append(str(source.relative_to(TREE)))
for other in (check / "src").rglob("*"):
    if other.is_file() and not (TREE / other.relative_to(check)).exists():
        different.append("extra " + str(other.relative_to(check)))
print("verify:", "identical" if not different else different[:10])
remove(base)
remove(check)
if wanted != TREE:
    remove(wanted)
sys.exit(1 if different else 0)
