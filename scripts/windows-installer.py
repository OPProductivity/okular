# SPDX-License-Identifier: GPL-2.0-or-later
"""Package a validated Windows Craft prefix and test the installed runtime."""
import argparse
import hashlib
import json
import os
import re
import runpy
import shutil
import subprocess
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
APP = "Okular (OPProductivity Fork)"
APP_KEY = r"Software\OPProductivity\OkularInstaller"
PROG_ID = r"Software\Classes\OPProductivity.OkularInstaller.PDF"
APP_EXES = {
    "okular.exe", "okular-spectre-render.exe", "gswin64c.exe",
    "gpg.exe", "gpgsm.exe", "gpg-agent.exe", "gpgconf.exe", "dirmngr.exe",
    "gpgme-w32spawn.exe", "gpg-connect-agent.exe", "gpgv.exe",
    "dbus-daemon.exe", "kioworker.exe", "kbuildsycoca6.exe", "kconf_update.exe",
    "ksecretd.exe", "purposeprocess.exe", "snoretoast.exe",
}
DATA = (
    "bin/data", "bin/locale", "bin/plugins", "bin/lua", "bin/sasl2", "bin/hrtfs",
    "certs", "etc/dbus-1", "etc/ssl", "etc/cacert.pem", "licenses", "qml",
    "share/fonts", "share/locale", "share/poppler", "translations",
)
NOTICE = re.compile(r"^(copying|copyright|licen[cs]e|notice)([._-].*)?$", re.IGNORECASE)
BUILD_PLUGINS = {"designer", "qmllint", "qmlls", "qmltooling"}
BUILD_DLLS = {"libclang.dll", "llvm-c.dll", "lto.dll", "liblldb.dll", "libremarks.dll"}
BUILD_SUFFIXES = {".a", ".cmake", ".exp", ".la", ".lib", ".obj", ".pc", ".pdb", ".prl"}
REQUIRED = (
    "bin/okular.exe", "bin/okular-spectre-render.exe", "bin/Okular6Core.dll",
    "bin/Qt6Core.dll", "bin/Qt6Qml.dll", "bin/Qt6TextToSpeech.dll", "bin/gsdll64.dll",
    "bin/poppler.dll", "bin/poppler-qt6.dll", "bin/msvcp140.dll", "bin/vcruntime140.dll",
    "bin/vcruntime140_1.dll", "plugins/kf6/parts/okularpart.dll",
    "plugins/platforms/qwindows.dll", "plugins/platforms/qoffscreen.dll",
    "plugins/okular_generators/okularGenerator_poppler.dll",
)
MANIFEST = "install-manifest.json"


def identity(path):
    with path.open("rb") as stream:
        return {"bytes": path.stat().st_size, "sha256": hashlib.file_digest(stream, "sha256").hexdigest()}


def runtime_paths(prefix):
    for path in (prefix / "bin").iterdir():
        name = path.name.casefold()
        if path.is_file() and (name in APP_EXES or (path.suffix.lower() == ".dll" and name not in BUILD_DLLS)):
            yield path
    for root in DATA:
        path = prefix / root
        if path.is_file():
            yield path
        elif path.is_dir():
            yield from path.rglob("*")
    for path in (prefix / "plugins").iterdir():
        if path.is_dir() and path.name not in BUILD_PLUGINS:
            yield from path.rglob("*")
    for path in (prefix / "libexec").glob("*.exe"):
        if path.name.startswith("gpg-") or path.name in {"keyboxd.exe", "scdaemon.exe"}:
            yield path
    for path in (prefix / "share/doc").rglob("*"):
        if NOTICE.fullmatch(path.name):
            yield path


def package(prefix, work, makensis, commit):
    if not re.fullmatch(r"[a-f0-9]{40}", commit):
        raise ValueError("Provide the full source commit")
    if any(not (prefix / name).is_file() for name in REQUIRED):
        raise ValueError("The Craft prefix does not contain all required Windows runtime files")
    if work.is_relative_to(prefix) or prefix.is_relative_to(work):
        raise ValueError("Choose a separate output directory")
    payload = work / "runtime"
    payload.mkdir(parents=True)
    for source in runtime_paths(prefix):
        if not source.is_file() or source.suffix.lower() in BUILD_SUFFIXES:
            continue
        relative = source.relative_to(prefix)
        portable = relative.as_posix()
        if source.is_symlink() or not source.resolve().is_relative_to(prefix) or re.search(r'[$"\x00-\x1f]', portable):
            raise ValueError(f"Unsafe runtime source path: {relative}")
        dest = payload / relative
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, dest)
    # Resolve Qt plugins and QML relative to the installed executable.
    (payload / "bin/qt.conf").write_text("[Paths]\nPrefix=..\nLibraryExecutables=bin\n", encoding="ascii")
    shutil.copytree(HERE.parent / "LICENSES", payload / "licenses/Okular")
    (payload / "licenses/Okular/SOURCE.txt").write_text(
        f"Okular Windows fork source: https://github.com/OPProductivity/okular/tree/{commit}\n"
        f"Build and dependency recipes: https://github.com/OPProductivity/okular/blob/{commit}/docs/windows-craft-build.md\n",
        encoding="utf-8",
    )
    files = sorted(path.relative_to(payload) for path in payload.rglob("*") if path.is_file())
    manifest = {"source_commit": commit, "arch": "x64", "files": {
        path.as_posix(): identity(payload / path) for path in files
    }}
    (payload / MANIFEST).write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    # Remove only files supplied by this installer and directories that are empty.
    directories = {parent for path in files for parent in path.parents if parent != Path(".")}
    removal = [f'Delete "$INSTDIR\\{path}"' for path in [*files, Path(MANIFEST)]]
    removal.extend(f'RMDir "$INSTDIR\\{path}"' for path in sorted(directories, key=lambda p: (-len(p.parts), p)))
    remove_list = work / "remove.nsh"
    remove_list.write_text("\n".join(removal) + "\n", encoding="utf-8-sig")
    installer = work / f"Okular-Fork-{commit[:12]}-x64.exe"
    subprocess.run([makensis, "/V2", f"/DOUTPUT={installer}", f"/DPAYLOAD={payload}",
                    f"/DREMOVE_LIST={remove_list}", f"/DREVISION={commit[:12]}",
                    HERE / "windows-installer.nsi"], check=True)
    (work / "installer-sha256.txt").write_text(
        f"{identity(installer)['sha256']}  {installer.name}\n", encoding="ascii")
    print(f"{installer} ({installer.stat().st_size:,} bytes, {len(files):,} runtime files)")


def registry_value(path, name=""):
    import winreg
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, path) as key:
            return winreg.QueryValueEx(key, name)[0]
    except FileNotFoundError:
        return None


def pdf_registration():
    return (
        registry_value(PROG_ID + r"\shell\open\command"),
        registry_value(r"Software\RegisteredApplications", APP),
        registry_value(APP_KEY + r"\Capabilities\FileAssociations", ".pdf"),
    )


def pdf_default():
    path = r"Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\.pdf"
    return (registry_value(path + r"\UserChoice", "ProgId"),
            registry_value(path + r"\UserChoiceLatest\ProgId", "ProgId"))


def test_installer(installer, work, fixture, register):
    if work.exists():
        raise ValueError("Use a new installer test directory")
    work.mkdir(parents=True)
    target = work / "test prefix"
    system = Path(os.environ["SYSTEMROOT"])
    env = {name: value for name, value in os.environ.items()
           if not name.upper().startswith(("QT_", "QML", "CRAFT", "OKULAR_TEST_INSTANCE"))}
    env["PATH"] = os.pathsep.join(map(str, (system / "System32", system)))
    env["QT_QPA_PLATFORM"] = "offscreen"
    previous = pdf_registration()
    saved_default = pdf_default()
    if register and any(previous):
        raise ValueError("Registration testing needs a clean Windows profile")
    cmd = [installer, "/S", *([] if register else ["/NoRegister"]), f"/D={target}"]
    # /D must be the unquoted final option, even when the path contains spaces.
    subprocess.run(subprocess.list2cmdline(cmd[:-1]) + f" {cmd[-1]}", env=env, cwd=work, check=True, timeout=300)
    content = json.loads((target / MANIFEST).read_text(encoding="utf-8"))
    for name, expected in content["files"].items():
        if identity(target / name) != expected:
            raise ValueError(f"Installer payload mismatch: {name}")
    expected_registration = (f'"{target / "bin/okular.exe"}" "%1"',
                             APP_KEY + r"\Capabilities", PROG_ID.rsplit("\\", 1)[-1]) if register else previous
    if pdf_registration() != expected_registration or pdf_default() != saved_default:
        raise ValueError("PDF registration or the pre-existing default does not match the test mode")
    isolated = runpy.run_path(str(HERE / "windows-craft-prefix.py"))
    modules = isolated["smoke"](target, None, fixture, work / "installed-pdf.log", env)
    expected_modules = {"bin/msvcp140.dll", "bin/vcruntime140.dll"}
    if not expected_modules.issubset({name.lower() for name in modules}):
        raise ValueError("The package did not load its app-local C++ runtime")
    # A repeat must fail cleanly and an uninstall must leave unrelated files in place.
    if subprocess.run(subprocess.list2cmdline(cmd[:-1]) + f" {cmd[-1]}",
                      env=env, cwd=work, timeout=60).returncode == 0:
        raise ValueError("Installer unexpectedly accepted a non-empty directory")
    unrelated = target / "keep.txt"
    unrelated.write_text("test file", encoding="ascii")
    subprocess.run([target / "Uninstall.exe", "/S"], env=env, cwd=work, check=True, timeout=120)
    deadline = time.monotonic() + 120
    while (target / "Uninstall.exe").exists() and time.monotonic() < deadline:
        time.sleep(0.5)
    if list(target.iterdir()) != [unrelated]:
        raise ValueError("Uninstall failed to remove its payload or removed an unrelated file")
    if pdf_registration() != previous or pdf_default() != saved_default:
        raise ValueError("Uninstall did not restore the expected registration state")
    result = {"source_commit": content["source_commit"], "installer": identity(installer),
              "registration_tested": register, "pdf_modules": modules, "uninstall": "passed"}
    (work / "installer-test.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    print("Verified installer payload, independent PDF launch, existing-directory guard, and uninstall.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    subcommands = parser.add_subparsers(dest="action", required=True)
    build = subcommands.add_parser("package")
    for name in ("prefix", "work", "makensis"):
        build.add_argument(f"--{name}", type=Path, required=True)
    build.add_argument("--commit", required=True)
    test = subcommands.add_parser("test")
    for name in ("installer", "work", "fixture"):
        test.add_argument(f"--{name}", type=Path, required=True)
    test.add_argument("--register", action="store_true", help="Exercise app registration on a clean test profile")
    args = parser.parse_args()
    if args.action == "package":
        package(args.prefix.resolve(strict=True), args.work.resolve(), args.makensis.resolve(strict=True), args.commit)
    else:
        test_installer(args.installer.resolve(strict=True), args.work.resolve(),
                       args.fixture.resolve(strict=True), args.register)


if __name__ == "__main__":
    main()
