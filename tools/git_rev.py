# PlatformIO pre-build script: stamps the firmware with the git revision it
# was built from (LEAFDASH_GIT, e.g. "3135b1a", with "+" if there were
# uncommitted changes). Shown in MENU -> About and on the web page.
import subprocess
Import("env")

def git(*args):
    try:
        return subprocess.check_output(["git"] + list(args), cwd=env["PROJECT_DIR"], stderr=subprocess.DEVNULL).decode().strip()
    except Exception:
        return ""

rev = git("rev-parse", "--short", "HEAD") or "unknown"
if rev != "unknown" and git("status", "--porcelain", "--untracked-files=no"):
    rev += "+"
env.Append(CPPDEFINES=[("LEAFDASH_GIT", '\\"%s\\"' % rev)])
