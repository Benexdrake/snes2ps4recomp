#!/usr/bin/env python3
"""SNES to PS4: builds a pkg from a snesrecomp PC project without changing it.

  python snes2ps4.py <game> [step ...] [--all]

Steps (default: build pkg):
  ref     configure the PC project in work/<game>/ref (source list and settings)
  pgo     record a profile: instrumented PC build in work/<game>/pgo, played by
          games/<game>/pgo-script.txt without a window; build then uses it
  build   compile and link for PS4 (--all: recompile every file)
  pkg     package work/<game>/<content id>.pkg
"""
import os, shutil, subprocess, sys, tomllib

ROOT = os.path.dirname(os.path.abspath(__file__)).replace("\\", "/")
CORE = ROOT + "/core"
LLVM = os.path.expanduser("~/.local/share/retcomm/toolchains/cmake-clang-v1/1.0.14/bin").replace("\\", "/")
# SDL scancodes of the keys a cheat plugin polls
SCANCODES = {**{"F%d" % n: 57 + n for n in range(1, 13)},
             **{chr(ord("A") + n): 4 + n for n in range(26)}}


def run(*cmd, env):
    print("+", " ".join(cmd), flush=True)
    if subprocess.run(cmd, env=env).returncode:
        sys.exit("step failed")


def c_string(text):
    return '"%s"' % str(text).replace("\\", "\\\\").replace('"', '\\"')


def write_menu(g, proj, work):
    """Table of the game's menu entries (core/compat/orbis_menu.h)."""
    def version(package):
        d = proj + "/mods/preloaded/packages/" + package
        if not os.path.isdir(d):
            sys.exit("ps4.toml names a mod package the PC project does not have: " + package)
        return sorted(os.listdir(d))[-1]

    menu = g.get("menu", {})
    rows = []
    for c in menu.get("cheats", []):
        rows.append(dict(c, kind="ORBIS_MENU_CHEAT", key=SCANCODES[c["key"]]))
    rows += [dict(m, kind="ORBIS_MENU_MOD") for m in menu.get("mods", [])]
    rows += [dict(o, kind="ORBIS_MENU_OPTION") for o in menu.get("options", [])]
    text = '#include "orbis_menu.h"\nconst OrbisMenuItem orbis_menu_items[] = {\n'
    for r in rows:
        values, names = r.get("values", []), r.get("names", [])
        assert len(values) == len(names) <= 4, r["label"]
        text += "    { %s, %s, %s, %s, %s, %s, { %s }, { %s }, %d, %d, %d },\n" % (
            r["kind"], c_string(r["label"]), c_string(r["package"]), c_string(version(r["package"])),
            c_string(r["feature"]), c_string(r.get("option", "")),
            ", ".join(map(c_string, values)) or "0", ", ".join(map(c_string, names)) or "0",
            len(values), r.get("key", 0) if r["kind"] == "ORBIS_MENU_CHEAT" else 0,
            int(r.get("default", True)))
    text += "    { 0 } };\nconst int orbis_menu_item_count = %d;\n" % len(rows)
    path = work + "/gen/orbis_menu_items.c"
    if not os.path.exists(path) or open(path).read() != text:
        with open(path, "w", newline="\n") as f:
            f.write(text)


def configure(proj, out, env, *extra):
    # FUSED: the framework's faster ROM read path of the interpreter, which runs
    # most of a game on the console. Both builds must use the same code.
    run(LLVM + "/cmake.exe", "-S", proj, "-B", out, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
        "-DCMAKE_C_COMPILER=" + LLVM + "/clang.exe", "-DCMAKE_CXX_COMPILER=" + LLVM + "/clang++.exe",
        "-DSNESRECOMP_INTERP_READ_IMPL=FUSED", *extra, env=env)


def pgo(g, gdir, proj, work, env):
    """Profile of the PC build running the game by script, without a window."""
    d, raw = work + "/pgo", work + "/profile"
    flag = "-fprofile-instr-generate"
    extra = ["-DCMAKE_C_FLAGS=" + flag, "-DCMAKE_CXX_FLAGS=" + flag, "-DCMAKE_EXE_LINKER_FLAGS=" + flag]
    if os.path.isdir(proj + "/build/_deps/sdl3-src"):
        extra.append("-DSNESRECOMP_SDL3_SOURCE_DIR=" + proj + "/build/_deps/sdl3-src")
    configure(proj, d, env, *extra)
    run(LLVM + "/cmake.exe", "--build", d, "--parallel", env=env)
    exe = [f for f in os.listdir(d) if f.endswith(".exe")]
    assert len(exe) == 1, exe
    shutil.rmtree(raw, ignore_errors=True)
    os.makedirs(raw)
    os.makedirs(d + "/saves", exist_ok=True)
    for old in os.listdir(d + "/saves"):
        os.remove(d + "/saves/" + old)
    cmd = [d + "/" + exe[0], g["rom"], "--no-launcher", "--config", CORE + "/config.ini",
           "--script", gdir + "/pgo-script.txt"]
    if os.path.exists(gdir + "/pgo-state.sav"):          # a save state of your own, not in git
        cmd += ["--load-state", gdir + "/pgo-state.sav"]
    run_env = dict(env, LLVM_PROFILE_FILE=raw + "/run-%p.profraw", SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy")
    print("+", " ".join(cmd), flush=True)
    with open(work + "/pgo-run.log", "w") as log:
        subprocess.run(cmd, cwd=d, env=run_env, stdout=log, stderr=log, timeout=900)
    files = [raw + "/" + f for f in os.listdir(raw) if os.path.getsize(raw + "/" + f)]
    if not files:
        sys.exit("no profile written, see " + work + "/pgo-run.log")
    run(LLVM + "/llvm-profdata.exe", "merge", "-o", work + "/game.profdata", *files, env=env)


def main(argv):
    args = [a for a in argv if not a.startswith("--")]
    if not args:
        sys.exit(__doc__)
    name, steps = args[0], args[1:] or ["build", "pkg"]
    gdir = ROOT + "/games/" + name
    with open(gdir + "/ps4.toml", "rb") as f:
        g = tomllib.load(f)
    proj = os.path.abspath(os.path.join(ROOT, g["project"])).replace("\\", "/")
    work = ROOT + "/work/" + name
    os.makedirs(work + "/gen", exist_ok=True)

    env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
    env["PATH"] = LLVM.replace("/", os.sep) + os.pathsep + env["PATH"]
    values = {"PROJECT": proj, "WORK": work, "NAME": name, "DATA": "/data/recompdev/snes/" + name,
              "ROM": g["rom"], "TITLE": g["title"], "TITLE_ID": g["title_id"],
              "CONTENT_ID": g["content_id"], "VERSION": g["version"]}
    env.update({"PS4R_" + k: v for k, v in values.items()})
    env["PS4R_COVER"] = gdir + "/" + g["cover"] if "cover" in g and os.path.exists(gdir + "/" + g["cover"]) else ""
    bash = shutil.which("bash", path=r"C:\Program Files\Git\bin") or "bash"

    if "ref" not in steps and "build" in steps and not os.path.exists(work + "/ref/build.ninja"):
        steps = ["ref"] + steps
    for step in steps:
        if step == "ref":
            if not os.path.isdir(proj + "/src/gen") or not os.listdir(proj + "/src/gen"):
                sys.exit("generate the game code in the PC project first (tools/regen.sh)")
            # configure only: nothing is compiled and the PC project stays untouched
            configure(proj, work + "/ref", env, "-DSNESRECOMP_SDL_GLES2_ONLY=ON", "-DSDL2_DIR=" + CORE + "/cmake")
        elif step == "pgo":
            pgo(g, gdir, proj, work, env)
        elif step == "build":
            write_menu(g, proj, work)
            run(sys.executable, CORE + "/compile.py", *[a for a in argv if a == "--all"], env=env)
            run(bash, CORE + "/link.sh", env=env)
        elif step == "pkg":
            run(bash, CORE + "/package.sh", env=env)
        else:
            sys.exit("unknown step " + step)


if __name__ == "__main__":
    main(sys.argv[1:])
