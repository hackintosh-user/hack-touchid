#!/bin/bash
# Builds NativeTouchID's daemon with HTID's VFS5011 driver added. Needs Xcode.
set -euo pipefail
SEP="$(cd "$(dirname "$0")" && pwd)"
HTID="$(cd "$SEP/../.." && pwd)"
SRC="$SEP/build/NativeTouchID"
OUT="$SEP/build/dist"

[ -d "$SRC" ] || git clone --depth 1 --branch 1.0.1 --recurse-submodules --shallow-submodules \
    https://github.com/lzhoang2801/NativeTouchID "$SRC"
git -C "$SRC" checkout -q -- NativeTouchID/daemon/sensors/ntid_sensor_registry.cpp \
    NativeTouchID/daemon/core/ntid_daemon_main.cpp
DRV="$SRC/NativeTouchID/daemon/sensors/vfs5011"
mkdir -p "$DRV" "$OUT"
cp "$SEP"/ntid_vfs5011.{cpp,hpp} "$HTID/vfs5011/vfs5011_proto.h" "$DRV/"

python3 - "$HTID/vfs5011/vfs5011_daemon.c" "$DRV" "$SRC/NativeTouchID/daemon/sensors/ntid_sensor_registry.cpp" <<'PY'
import re, sys
daemon, drv, registry = sys.argv[1:]
s = open(daemon).read()

def between(start, end):
    a = s.index(start)
    return s[a:s.index(end, a)]

tables = between("enum action_type", "/* Attempts a bulk transfer")
defines = between("#define CAPTURE_LINES", "static int get_deviation(")
funcs = between("static int get_deviation(", "/* Runs the full pipeline")
open(drv + "/vfs5011_tables.inc", "w").write(tables)
# calloc results need casts in C++
funcs = re.sub(r"(int|unsigned char) \*(\w+) = calloc\(", r"\1 *\2 = (\1 *)calloc(", funcs)
open(drv + "/vfs5011_assemble.inc", "w").write(defines + funcs)

r = open(registry).read()
r = r.replace('#include <stdio.h>\n', '#include <stdio.h>\n\n#include "vfs5011/ntid_vfs5011.hpp"\n', 1)
r = r.replace("registerBuiltInDrivers() {\n", "registerBuiltInDrivers() {\n    registerDriver(NTIDVFS5011Sensor::staticDescriptor(), []() { return std::make_unique<NTIDVFS5011Sensor>(); });\n", 1)
open(registry, "w").write(r)
PY

# VFS5011 drops off USB and is back within milliseconds when re-armed. Keep the
# session (and the enrollment in progress) if it is still there half a second later.
python3 - "$SRC/NativeTouchID/daemon/core/ntid_daemon_main.cpp" <<'PY'
import sys
path = sys.argv[1]
s = open(path).read()
anchor = "        if (detachedActive) {\n"
assert anchor in s
s = s.replace(anchor, """        if (detachedActive && activeDriverID == "vfs5011") {
            usleep(500000);
            io_iterator_t again = IO_OBJECT_NULL;
            if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching(kIOUSBDeviceClassName), &again) ==
                KERN_SUCCESS) {
                io_service_t dev = IO_OBJECT_NULL;
                while ((dev = IOIteratorNext(again)) != IO_OBJECT_NULL) {
                    int ids[2] = {0, 0};
                    const CFStringRef keys[2] = {CFSTR(kUSBVendorID), CFSTR(kUSBProductID)};
                    for (int i = 0; i < 2; i++) {
                        CFTypeRef v = IORegistryEntryCreateCFProperty(dev, keys[i], kCFAllocatorDefault, 0);
                        if (v) {
                            CFNumberGetValue((CFNumberRef)v, kCFNumberIntType, &ids[i]);
                            CFRelease(v);
                        }
                    }
                    if (ids[0] == 0x138a && ids[1] == 0x0018) {
                        (void)IORegistryEntryGetRegistryEntryID(dev, &activeEntryID);
                        detachedActive = false;
                        fprintf(stderr, "[ntid] vfs5011 reconnected; keeping session\\n");
                    }
                    IOObjectRelease(dev);
                }
                IOObjectRelease(again);
            }
        }
""" + anchor, 1)
open(path, "w").write(s)
PY

for t in ntidd ntidctl; do
    xcodebuild -project "$SRC/NativeTouchID.xcodeproj" -target "$t" -configuration Debug \
        SYMROOT="$SRC/build" -quiet build
    cp "$SRC/build/Debug/$t/$t" "$OUT/"
done
cp "$SRC/Tools/install_daemon.sh" "$OUT/"
find "$SRC" -name com.lzhoang2801.ntidd.plist -exec cp {} "$OUT/" \;
echo "Built. Install with: sudo $OUT/install_daemon.sh --debug"
