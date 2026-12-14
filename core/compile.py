"""Compiles one game for Orbis from the source list of the PC project.
Started by snes2ps4.py, which passes the game settings in PS4R_* variables."""
import hashlib, os, re, shlex, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__)).replace("\\", "/")
WORK = os.environ["PS4R_WORK"]        # everything written goes here
T = (os.environ.get("OO_PS4_TOOLCHAIN") or os.path.expanduser("~/.local/share/openorbis-0.5.4/x/OpenOrbis/PS4Toolchain")).replace("\\", "/")
LLVM = os.path.expanduser("~/.local/share/retcomm/toolchains/cmake-clang-v1/1.0.14/bin").replace("\\", "/")
OUT = WORK + "/obj"
os.makedirs(OUT, exist_ok=True)

# Desktop-only parts: the launcher (ImGui/OpenGL) and Generate & rebuild.
SKIP = re.compile(r"/recomp-ui/|snesrecomp_codegen_host|\.rc$")
SKIP_INC = re.compile(r"/recomp-ui/|/snesrecomp/host$")
SKIP_DEF = re.compile(r"-D(RECOMP_)")


def split(s):
    return shlex.split(s.replace("$ ", " ").replace("$:", ":").replace("$$", "$"))


# every source keeps the DEFINES/INCLUDES the PC build gives it
ninja = open(WORK + "/ref/build.ninja", encoding="utf-8").read()
RULES = {}
for m in re.finditer(r"\nbuild \S+\.obj: (?:C|CXX)_COMPILER\S* (.+?)(?= \||\n)[^\n]*\n((?:  [^\n]*\n)*)", ninja):
    src = m.group(1).replace("$ ", " ").replace("$:", ":").replace("\\", "/")
    if SKIP.search(src):
        continue
    v = dict(l.strip().split(" = ", 1) for l in m.group(2).splitlines() if " = " in l)
    inc = [i for i in split(v.get("INCLUDES", "")) if i != "-isystem" and not SKIP_INC.search(i)]
    RULES[src] = ([d for d in split(v.get("DEFINES", "")) if not SKIP_DEF.match(d)], inc)

ORBIS = ["-DSNES_ORBIS=1", "-D_GNU_SOURCE", "-D_BSD_SOURCE",
         *("-DORBIS_%s=\"%s\"" % (k, os.environ["PS4R_" + k]) for k in ("DATA", "NAME"))]
COMMON = ["--target=x86_64-pc-freebsd12-elf", "-fPIE", "-funwind-tables", "-femulated-tls", "-march=btver2",
          "-O3", "-flto=full", "-DNDEBUG", "-ffp-contract=off", "-isysroot", T, *ORBIS,
          "-I" + HERE + "/compat", "-isystem", T + "/include/SDL2", "-include", "orbis_compat.h"]



def threaded_ppu():
    """Draw the picture on several cores (patches/ppu-threads.patch), for games
    on the framework's beam frame driver. The PC project is only read: the
    patch goes into copies of the framework files under work/."""
    driver = next((s for s in RULES if s.endswith("/runner/src/beam_frame_driver.c")), None)
    ppu = next((s for s in RULES if s.endswith("/runner/src/snes/ppu.c")), None)
    if not driver or not ppu:
        print("threaded drawing: not available, the game does not use the beam frame driver")
        return
    src = driver.rsplit("/", 1)[0]
    files = ["beam_frame_driver.c", "snes/ppu.c", "snes/ppu.h"]
    patch = HERE + "/patches/ppu-threads.patch"
    tmp, copy = WORK + "/framework.new", WORK + "/framework"
    shutil.rmtree(tmp, ignore_errors=True)
    for f in files:
        os.makedirs(os.path.dirname(tmp + "/runner/src/" + f), exist_ok=True)
        shutil.copy2(src + "/" + f, tmp + "/runner/src/" + f)
    # the copies sit inside this repository's work/ folder: keep git from using it
    git = dict(os.environ, GIT_CEILING_DIRECTORIES=WORK)
    apply = ["git", "apply", "--ignore-whitespace", patch]
    r = subprocess.run(apply, cwd=tmp, env=git, capture_output=True, text=True)
    if r.returncode and subprocess.run(apply + ["--reverse", "--check"], cwd=tmp, env=git, capture_output=True).returncode:
        print("threaded drawing: not available, the patch does not fit this framework version")
        print(r.stderr.strip())
        return
    for f in files:                       # rewrite only what changed (rebuild times)
        old, new = copy + "/runner/src/" + f, tmp + "/runner/src/" + f
        if not os.path.exists(old) or open(old, "rb").read() != open(new, "rb").read():
            os.makedirs(os.path.dirname(old), exist_ok=True)
            shutil.copyfile(new, old)
    shutil.rmtree(tmp)
    for orig, f in ((driver, files[0]), (ppu, files[1])):
        d, i = RULES.pop(orig)
        d = d + ["-DSNESRECOMP_PPU_WORKERS=1"] if "-DSNESRECOMP_PPU_WORKERS=1" not in d else d
        # the patched header first: other framework headers include the original
        RULES[copy + "/runner/src/" + f] = (d, i + ["-I" + src, "-I" + src + "/snes",
                                                   "-include", copy + "/runner/src/snes/ppu.h"])
    workers = src + "/render_workers.c"
    RULES.setdefault(workers, RULES[copy + "/runner/src/beam_frame_driver.c"])
    print("threaded drawing: on")


threaded_ppu()

port = [HERE + "/port/" + f for f in sorted(os.listdir(HERE + "/port")) if f.endswith(".c")]
port += [WORK + "/gen/" + f for f in sorted(os.listdir(WORK + "/gen")) if f.endswith(".c")]
SOURCES = list(RULES) + port
# profile of a scripted PC run (snes2ps4.py <game> pgo), optional
PROFILE = WORK + "/game.profdata"
if os.path.exists(PROFILE):
    COMMON += ["-fprofile-instr-use=" + PROFILE, "-Wno-profile-instr-unprofiled", "-Wprofile-instr-out-of-date"]


def obj(src):
    return OUT + "/" + os.path.basename(src) + "." + hashlib.md5(src.encode()).hexdigest()[:6] + ".o"


def one(src):
    o = obj(src)
    newest = max(os.path.getmtime(p) for p in (src, __file__, PROFILE, WORK + "/ref/build.ninja") if os.path.exists(p))
    if "--all" not in sys.argv and os.path.exists(o) and os.path.getmtime(o) > newest:
        return None
    d, i = RULES.get(src, ([], []))
    cpp = src.endswith(".cpp")
    cmd = [LLVM + ("/clang++" if cpp else "/clang")] + COMMON + d + i
    if src.endswith("/orbis_emutls.c"):     # called by code the linker generates: must not be LTO
        cmd.remove("-flto=full")
    cmd += ["-std=gnu++20", "-fexceptions", "-isystem", T + "/include/c++/v1"] if cpp else ["-std=gnu11"]
    cmd += ["-isystem", T + "/include", "-c", src, "-o", o]
    r = subprocess.run(cmd, capture_output=True, text=True, errors="replace")
    if r.returncode:
        if os.path.exists(o):
            os.remove(o)
        return src, r.stderr
    return None


with ThreadPoolExecutor(os.cpu_count()) as ex:
    failed = [r for r in ex.map(one, SOURCES) if r]
with open(WORK + "/errors.txt", "w", encoding="utf-8") as f:
    for src, err in failed:
        f.write("=== " + src + "\n" + err + "\n")
print("sources", len(SOURCES), "failed", len(failed))
for src, err in failed:
    errs = [l for l in err.splitlines() if "error:" in l]
    print(" ", os.path.basename(src), len(errs), "|", re.sub(r"^.*?(error:)", r"\1", errs[0] if errs else "?")[:170])
with open(WORK + "/objs.rsp", "w", encoding="utf-8") as f:
    for s in SOURCES:
        f.write('"' + obj(s) + '"\n')
sys.exit(1 if failed else 0)
