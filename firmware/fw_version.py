# PlatformIO pre-script: pass the firmware's semantic version to the build as
# FW_VERSION, which the device reports in its !READY banner and in answer to
# VERSION (see PROTOCOL.md). The rule - release tags vX.Y.Z, development builds
# X.Y.(Z+1)-dev+<hash> - lives in version.py, shared with the web panel's
# make_manifest.py so the board and a published image always agree. Outside a
# git checkout, or without git, main.c falls back to "unknown".
import sys

Import("env")

sys.path.insert(0, env.subst("$PROJECT_DIR"))
try:
    import version
    fw, _, _ = version.compute(env.subst("$PROJECT_DIR"))
except Exception:
    fw = ""

if fw:
    env.Append(CPPDEFINES=[("FW_VERSION", env.StringifyMacro(fw))])
