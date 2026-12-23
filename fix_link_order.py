# Force the linker to use NimBLE-Arduino's own host stack instead of the
# prebuilt NimBLE host inside the Arduino core's libbt.a. PlatformIO links
# libNimBLE-Arduino.a before libbt.a, but forward references created by
# HijelHID_BLEKeyboard are resolved from libbt.a first, mixing two NimBLE
# host versions (GATT reset fails with rc=3).
# Whole-archiving the NimBLE-Arduino archive loads all of its symbols before
# libbt.a is scanned, so libbt.a only provides the BLE controller.
Import("env")
import glob
import os

added = []


def inject_nimble(env):
    if added:
        return
    bdir = env.subst("$BUILD_DIR")
    libs = glob.glob(os.path.join(bdir, "lib*", "libNimBLE-Arduino.a"))
    if not libs:
        return
    lib = libs[0].replace("\\", "/")
    env.Append(LINKFLAGS=["-Wl,--whole-archive", '"%s"' % lib, "-Wl,--no-whole-archive"])
    added.append(lib)


inject_nimble(env)
env.AddPreAction("$BUILD_DIR/${PROGNAME}.elf", lambda source, target, env: inject_nimble(env))
