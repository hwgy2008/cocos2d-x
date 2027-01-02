"""Runs a cpp-tests build in golden mode and compares runs.

  python golden_runner.py run  <exe> <out> [--mode capture|bench] [--shards N] [--filter a,b] [--frames N] [--env K=V ...]
  python golden_runner.py run-android <serial> <out> [same options] [--package P] [--adb PATH]
  python golden_runner.py diff <outA> <outB> [--ignore <outA2>]

"run" restarts the process after a crash or hang and continues with the next case, so one broken case
does not hide the rest. "diff --ignore" drops cases that already differ between two runs of the same build.
"""
import collections
import argparse, io, os, pathlib, re, subprocess, sys, tarfile, time

CASE_TIMEOUT = 40


def run_shard(exe, out, shard, shards, args):
    result = out / f"result_{shard}.txt"
    start = 0
    crashes = []
    while True:
        env = dict(os.environ, CC_GOLDEN_MODE=args.mode, CC_GOLDEN_OUT=str(out), CC_GOLDEN_FILTER=args.filter,
                   CC_GOLDEN_SHARD=f"{shard}/{shards}", CC_GOLDEN_START=str(start))
        if args.frames:
            env["CC_GOLDEN_FRAMES"] = str(args.frames)
        env.update(item.split("=", 1) for item in args.env)
        # Pictures do not depend on speed, so other programs go first. Times do. Together with a restriction to a few processors
        # that others use too, a low priority can stop a case for minutes: set CC_GOLDEN_PRIORITY=normal then.
        lowers = args.mode != "bench" and env.get("CC_GOLDEN_PRIORITY") != "normal"
        priority = getattr(subprocess, "BELOW_NORMAL_PRIORITY_CLASS", 0) if lowers else 0
        write = "ab" if start else "wb"
        with open(out / f"errors_{shard}.txt", write) as errors, open(out / f"log_{shard}.txt", write) as log: # assertions and where a crash happened; what the engine says
            process = subprocess.Popen([str(exe)], cwd=exe.parent, env=env, stdout=log, stderr=errors, creationflags=priority)
        size, changed = -1, time.time()
        while process.poll() is None:
            time.sleep(0.2)
            now = result.stat().st_size if result.exists() else 0
            if now != size:
                size, changed = now, time.time()
            elif time.time() - changed > CASE_TIMEOUT:
                process.kill()
                process.wait()
                break
        lines = result.read_text(encoding="utf-8", errors="replace").splitlines() if result.exists() else []
        last = lines[-1] if lines else ""
        if process.returncode == 0:
            if last != "end" and args.mode == "capture":
                return crashes + [("incomplete", f"shard {shard} did not finish the capture")]
            return crashes
        if last == "end":
            return crashes + [("exit", f"after the last case, exit={process.returncode & 0xffffffff:#x}, see errors_{shard}.txt")]
        if not last.startswith("begin"):
            if not lines or crashes and crashes[-1] == ("exit", last):
                return crashes + [("fatal", f"exit code {process.returncode}, last line: {last}")]
            crashes.append(("exit", last))
            index = int(last.split()[1]) if last else 0
        else:
            index = int(last.split()[1])
            crashes.append(("crash", f"{last} exit={process.returncode & 0xffffffff:#x}"))
        if index < start:
            return crashes + [("fatal", f"shard {shard} stopped before case {start}")]
        start = index + 1


def check_native_sampling(exe, vertex_failed):
    """Check the translated vertex output independently of the engine's precision conversion."""
    import itertools, tempfile
    source = pathlib.Path(__file__).resolve().parent / "proj.mac" / "MetalSampling.mm"
    with tempfile.TemporaryDirectory() as scratch:
        binary = pathlib.Path(scratch) / "sampling"
        # Use the same architecture as the app even when the host can run both.
        arch = subprocess.check_output(["xcrun", "lipo", "-archs", str(exe)], stderr=subprocess.PIPE,
                                       text=True, timeout=CASE_TIMEOUT).split()
        target = ["-arch", arch[0]] if len(arch) == 1 else []
        optimizer = pathlib.Path("../../../external/glsl-optimizer")
        libraries = [str(optimizer / "prebuilt" / "mac" / name) for name in
                     ("libglsl_optimizer.a", "libglcpp-library.a", "libmesa.a")]
        subprocess.run(["xcrun", "clang++", *target, "-std=c++17", "-fobjc-arc", "-framework", "Foundation",
                        "-framework", "Metal", "-I", str(optimizer / "include"), source.name, *libraries, "-o", str(binary)],
                       cwd=source.parent, check=True, timeout=CASE_TIMEOUT)
        native = itertools.product(("float", "half"), ("nearest", "linear"), ("vertex", "paired"))
        layouts = itertools.product(("attributes", "translated"), ("xy", "xyzw"), ("direct", "indexed"))
        stages = ((stage, "xy", "indexed") for stage in ("translated-vertex", "translated-fragment"))
        match = ("matched", "xy", "indexed")
        controls = itertools.chain(native, layouts, stages, (match,)) if vertex_failed else (match,)
        for options in controls:
            print("Metal control:", *options, flush=True)
            try:
                result = subprocess.run([str(binary), *options], cwd=source.parent, env=dict(os.environ, MTL_DEBUG_LAYER="1"),
                                        timeout=CASE_TIMEOUT)
                print("  exit", result.returncode, flush=True)
                if options == match and result.returncode:
                    return False
            except subprocess.TimeoutExpired:
                print("  native draw timed out", flush=True)
                if options == match:
                    return False
        return True


def validate_metal(exe, out, args):
    """Isolate GPU faults: the OS may reject all later command buffers of a process after a hang."""
    failed = False
    vertex_failed = False
    for case in ("VertexTextureOnly", "VertexTextureWithUpdates", "VertexTextureWithFragmentReader",
                 "VertexTextureNearest", "VertexTexturePaired", "VertexTexturePairedNearest",
                 "VertexShadersCanReadTextures", "PropertyProgressTimer", "MissingInputsHaveDefaults",
                 "SpineColorsAreComputedExactly", "PointsHaveCoordinates", "RuleNothingWrong"):
        directory = out / ("validation_" + case)
        directory.mkdir(exist_ok=True)
        result = directory / "result_0.txt"
        if result.exists():
            result.unlink()
        probe = argparse.Namespace(**vars(args))
        name = "Regression/" + case
        probe.filter = "=" + name
        probe.env = [*args.env, "MTL_DEBUG_LAYER=1"]
        check_shader = case.startswith("Vertex") or case == "SpineColorsAreComputedExactly"
        if check_shader:
            probe.env.append("MTL_SHADER_VALIDATION=1")
        crashes = run_shard(exe, directory, 0, 1, probe)
        lines = result.read_text(encoding="utf-8", errors="replace").splitlines() if result.exists() else []
        errors = (directory / "errors_0.txt").read_text(encoding="utf-8", errors="replace").splitlines()
        messages = (directory / "log_0.txt").read_text(encoding="utf-8", errors="replace").splitlines()
        diagnostics = errors + messages
        markers = ("failed assertion", "assertion failed", "validation error", "gpu hang")
        errors = [line for line in diagnostics if any(text in line.lower() for text in markers)]
        if not any("Metal API Validation Enabled" in line for line in diagnostics):
            errors.append("Metal API validation was not confirmed")
        if check_shader and not any("Metal GPU Validation Enabled" in line for line in diagnostics):
            errors.append("Metal shader validation was not confirmed")
        errors.extend(line for line in messages if "render error:" in line and line not in errors)
        started = [line.split(" ", 2)[-1] for line in lines if line.startswith("begin ")]
        if started != [name]:
            errors.append(f"expected only {name}, started {started}")
        passed = [line for line in lines if line.startswith("pass ") and line.endswith(" " + name)]
        ok = len(passed) == 1 and lines[-1] == "end" and not crashes and not errors
        print(f"Metal validation {case}: {'passed' if ok else 'failed'}", flush=True)
        if not ok:
            failed = True
            vertex_failed |= case.startswith("Vertex")
            for kind, detail in crashes:
                print(f"  {kind}: {detail}")
            for line in errors[:3] + [line for line in lines if line.startswith("fail ")][:1]:
                print("  " + line[:240])
    if "CC_GOLDEN_THREADS=multi" not in args.env:
        try:
            if not check_native_sampling(exe, vertex_failed):
                failed = True
        except (OSError, subprocess.SubprocessError) as error:
            print("Metal control unavailable:", type(error).__name__, getattr(error, "returncode", None), flush=True)
            failed = True
    return int(failed)


def command_run(args):
    import concurrent.futures as futures
    exe, out = pathlib.Path(args.exe).resolve(), pathlib.Path(args.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    for old in list(out.glob("result_*.txt")) + list(out.glob("*.png")):
        old.unlink()
    begin = time.time()
    with futures.ThreadPoolExecutor(args.shards) as pool:
        crashes = [c for shard in pool.map(lambda i: run_shard(exe, out, i, args.shards, args), range(args.shards)) for c in shard]
    lines = [l for f in sorted(out.glob("result_*.txt")) for l in f.read_text(encoding="utf-8", errors="replace").splitlines()]
    code = report(args, lines, crashes, begin)
    # Regression cases make mistakes on purpose, so they are listed and not counted as failures.
    problems = collections.Counter(l.split("render error: ", 1)[1] for f in out.glob("log_*.txt") for l in f.read_text(encoding="utf-8", errors="replace").splitlines() if "render error: " in l)
    for text, times in problems.most_common(30):
        print(f"  render error {times}x: {text[:200]}")
    if args.mode == "capture" and not any(line.startswith(("ok ", "pass ", "fail ")) for line in lines):
        print("No captures or checks were recorded")
        code = 1
    if sys.platform == "darwin" and args.mode == "capture":
        if any(text.startswith("the GPU could not finish a frame") for text in problems):
            code = 1
        if not args.filter:
            code |= validate_metal(exe, out, args)
    return code


def report(args, lines, crashes, begin):
    count = {k: sum(l.startswith(k + " ") for l in lines) for k in ("ok", "skip", "nocapture", "bench", "pass", "fail")}
    print(f"{time.time() - begin:.0f}s {count} crashes={len(crashes)}")
    print("  " + " | ".join(sorted({l[5:] for l in lines if l.startswith("info ")})[:3]))
    for kind, text in crashes:
        print(f"  {kind}: {text}")
    failed = [l for l in lines if l.startswith("fail ")]
    for line in failed:
        print("  " + line)
    if args.mode == "bench":
        print("\n".join(sorted(l for l in lines if l.startswith(("bench", "limit")))))
    return 1 if crashes or failed else 0


class AndroidDevice:
    """Runs the installed, debuggable test app; options and results are files in its private directory."""

    def __init__(self, args):
        self.args = args
        self.home = f"/data/data/{args.package}/files"

    def adb(self, *command, **options):
        # adb reads its input even for commands that need none. An adb that hangs while it does so would block
        # every program started later with the same input.
        if "input" not in options:
            options["stdin"] = subprocess.DEVNULL
        try:
            return subprocess.run([self.args.adb, "-s", self.args.serial, *command], capture_output=True, timeout=600 if command[0] == "exec-out" else 60, **options).stdout
        except subprocess.TimeoutExpired:
            sys.exit(f"{self.args.serial} does not answer: adb {' '.join(command)}")

    def shell(self, command, **options):
        return self.adb("shell", command, **options).decode("utf-8", "replace")

    def app(self, command, **options):
        return self.shell(f"run-as {self.args.package} sh -c '{command}'", **options)

    @property
    def result(self):
        """The name of the file with the results, which depends on CC_GOLDEN_SHARD=<index>/<count>."""
        shard = next((item.split("=", 1)[1] for item in self.args.env if item.startswith("CC_GOLDEN_SHARD=")), "0/1")
        return f"result_{shard.split('/')[0]}.txt"

    def start(self, first):
        config = {"CC_GOLDEN_MODE": self.args.mode, "CC_GOLDEN_OUT": f"{self.home}/golden", "CC_GOLDEN_FILTER": self.args.filter, "CC_GOLDEN_START": first}
        if self.args.frames:
            config["CC_GOLDEN_FRAMES"] = self.args.frames
        config.update(item.split("=", 1) for item in self.args.env)
        self.shell(f"am force-stop {self.args.package}")
        # Some devices never see the end of the input, so the number of bytes to read is given.
        text = "".join(f"{k}={v}\n" for k, v in config.items()).encode()
        self.app(f"head -c {len(text)} > files/golden.cfg", input=text)
        self.shell(f"am start -n {self.args.package}/{self.args.activity}")

    def lines(self):
        return self.app(f"cat files/golden/{self.result} 2>/dev/null").splitlines()

    def is_running(self):
        return bool(self.shell(f"pidof {self.args.package}").strip())


def command_run_android(args):
    device = AndroidDevice(args)
    out = pathlib.Path(args.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    for old in list(out.glob("result_*.txt")) + list(out.glob("*.png")):
        old.unlink()
    device.app("rm -rf files/golden; mkdir -p files/golden")
    begin, first, crashes = time.time(), 0, []
    while True:
        device.start(first)
        count, changed = 0, time.time()
        time.sleep(2)
        while device.is_running():
            now = int(device.app(f"wc -l < files/golden/{device.result} 2>/dev/null") or 0)
            if now != count:
                count, changed = now, time.time()
            elif time.time() - changed > CASE_TIMEOUT:
                device.shell(f"am force-stop {args.package}")
            time.sleep(1)
        lines = device.lines()
        last = lines[-1] if lines else ""
        if last == "end":
            break
        if not last or len(crashes) > 40 or crashes and crashes[-1][1] == last:
            crashes.append(("fatal", f"last line: {last}"))
            break
        crashes.append(("crash" if last.startswith("begin") else "exit", last))
        first = int(last.split()[1]) + 1
    device.app("rm -f files/golden.cfg")
    (out / device.result).write_text("\n".join(lines) + "\n", encoding="utf-8")
    if "CC_GOLDEN_SAVE=0" not in args.env:
        archive = device.adb("exec-out", f"run-as {args.package} tar -cf - -C files golden")
        with tarfile.open(fileobj=io.BytesIO(archive)) as tar:
            for member in tar.getmembers():
                if member.name.endswith(".png") or "/trace_" in member.name:
                    (out / pathlib.PurePosixPath(member.name).name).write_bytes(tar.extractfile(member).read())
    return report(args, lines, crashes, begin)


def load(path):
    cases = {}
    for file in pathlib.Path(path).glob("result_*.txt"):
        for line in file.read_text(encoding="utf-8", errors="replace").splitlines():
            match = re.match(r"ok (\d+) (.+) (\d+x\d+) ([0-9a-f]{16})$", line)
            if match:
                cases[int(match[1])] = (match[2], match[3], match[4])
    return cases


def pixel_difference(a, b, index):
    try:
        import numpy as np
        from PIL import Image
        images = [np.asarray(Image.open(next(pathlib.Path(d).glob(f"{index:04d}_*.png"))).convert("RGB")).astype(int) for d in (a, b)]
    except (ImportError, StopIteration):
        return "?"
    if images[0].shape != images[1].shape:
        return "size"
    delta = np.abs(images[0] - images[1]).max(axis=2)
    return f"{(delta > 0).sum()} px, max {delta.max()}"


def command_diff(args):
    a, b = load(args.a), load(args.b)
    unstable = set()
    if args.ignore:
        other = load(args.ignore)
        unstable = {i for i in a if i not in other or a[i] != other[i]}
    missing = sorted(set(a) ^ set(b))
    different = [i for i in sorted(set(a) & set(b)) if a[i] != b[i] and i not in unstable]
    print(f"compared={len(set(a) & set(b))} unstable={len(unstable)} different={len(different)} missing={len(missing)}")
    for i in different:
        print(f"  {i:04d} {a[i][0]}: {pixel_difference(args.a, args.b, i)}")
    for i in missing:
        print(f"  only in {'A' if i in a else 'B'}: {i:04d} {(a.get(i) or b.get(i))[0]}")
    return 1 if different or missing else 0


parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
sub = parser.add_subparsers(dest="command", required=True)
run = sub.add_parser("run")
run.add_argument("exe"); run.add_argument("out")
run.add_argument("--shards", type=int, default=1)
android = sub.add_parser("run-android")
android.add_argument("serial"); android.add_argument("out")
android.add_argument("--package", default="org.cocos2dx.cpp_tests")
android.add_argument("--activity", default="org.cocos2dx.cpp_tests.AppActivity")
android.add_argument("--adb", default="adb")
for command in (run, android):
    command.add_argument("--mode", default="capture", choices=["capture", "bench"])
    command.add_argument("--filter", default="")
    command.add_argument("--frames", type=int, default=0)
    command.add_argument("--env", nargs="*", default=[])
diff = sub.add_parser("diff")
diff.add_argument("a"); diff.add_argument("b"); diff.add_argument("--ignore")
options = parser.parse_args()
sys.exit({"run": command_run, "run-android": command_run_android, "diff": command_diff}[options.command](options))
