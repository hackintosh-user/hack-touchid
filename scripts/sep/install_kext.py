#!/usr/bin/env python3
"""Add (or remove) NativeTouchID.kext in the booted OpenCore EFI.

  sudo python3 scripts/sep/install_kext.py path/to/NativeTouchID.kext
  sudo python3 scripts/sep/install_kext.py --uninstall
Add --dry-run to only show what would happen, --efi DIR to pick the EFI folder's volume.
"""
import argparse, os, plistlib, re, shutil, subprocess, sys, time

NAME = "NativeTouchID.kext"
BOOT_PATH_VAR = "4D1FDA02-38C7-4A6A-9CC6-4BCCA8B30102:boot-path"


def die(msg):
    sys.exit("install_kext: " + msg)


def run(*cmd):
    return subprocess.run(cmd, capture_output=True)


def booted_efi():
    """Mount the ESP OpenCore booted from and return its mount point."""
    out = run("nvram", BOOT_PATH_VAR).stdout.decode(errors="ignore")
    m = re.search(r"GPT,([0-9A-Fa-f-]{36})", out)
    if not m:
        die("OpenCore did not expose the boot path (Misc > Security > ExposeSensitiveData "
            "needs bit 0x01). Mount your EFI and pass --efi /Volumes/EFI")
    uuid = m.group(1).upper()
    r = run("diskutil", "mount", uuid)
    info = run("diskutil", "info", "-plist", uuid)
    mount = plistlib.loads(info.stdout).get("MountPoint") if info.returncode == 0 else None
    if not mount:
        die("could not mount the booted EFI: " + r.stderr.decode(errors="ignore").strip())
    return mount


def kext_entry(kext):
    with open(os.path.join(kext, "Contents", "Info.plist"), "rb") as f:
        info = plistlib.load(f)
    exe = info.get("CFBundleExecutable")
    if not exe or not os.path.isfile(os.path.join(kext, "Contents", "MacOS", exe)):
        die("the kext has no executable; build it or use a release build")
    return {"Arch": "x86_64", "BundlePath": NAME, "Comment": "HTID SEP-HTID",
            "Enabled": True, "ExecutablePath": "Contents/MacOS/" + exe,
            "MaxKernel": "", "MinKernel": "22.0.0", "PlistPath": "Contents/Info.plist"}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("kext", nargs="?")
    ap.add_argument("--efi")
    ap.add_argument("--uninstall", action="store_true")
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()
    if not args.uninstall and not args.kext:
        die("give the path to " + NAME)

    root = args.efi or booted_efi()
    oc = os.path.join(root, "EFI", "OC")
    config = os.path.join(oc, "config.plist")
    if not os.path.isfile(config):
        die("no OpenCore config at " + config)
    with open(config, "rb") as f:
        raw = f.read()
    cfg = plistlib.loads(raw)
    add = cfg["Kernel"]["Add"]
    names = [os.path.basename(e.get("BundlePath", "")) for e in add]
    dest = os.path.join(oc, "Kexts", NAME)

    if not args.uninstall:
        entry = kext_entry(args.kext)
        lilu = [i for i, n in enumerate(names) if n == "Lilu.kext" and add[i].get("Enabled")]
        if not lilu:
            die("Lilu.kext is not enabled in Kernel > Add")

    add[:] = [e for e in add if os.path.basename(e.get("BundlePath", "")) != NAME]
    if not args.uninstall:
        after = next(i for i, e in enumerate(add)
                     if os.path.basename(e.get("BundlePath", "")) == "Lilu.kext" and e.get("Enabled"))
        add.insert(after + 1, entry)

    print("EFI:    " + oc)
    print("Action: " + ("remove " if args.uninstall else "install ") + NAME)
    if args.dry_run:
        return

    backup = config + time.strftime(".htid-%Y%m%d-%H%M%S.bak")
    shutil.copyfile(config, backup)
    if not args.uninstall:
        shutil.rmtree(dest, ignore_errors=True)
        shutil.copytree(args.kext, dest, copy_function=shutil.copyfile)
    tmp = config + ".tmp"
    with open(tmp, "wb") as f:
        fmt = plistlib.FMT_BINARY if raw.startswith(b"bplist") else plistlib.FMT_XML
        plistlib.dump(cfg, f, fmt=fmt, sort_keys=False)
        f.flush()
        os.fsync(f.fileno())
    os.replace(tmp, config)
    if args.uninstall:
        shutil.rmtree(dest, ignore_errors=True)
    print("Backup: " + backup)
    print("Done. Reboot to apply.")


if __name__ == "__main__":
    main()
