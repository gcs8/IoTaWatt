"""Check one clean device build, run from Firmware (see firmware.yml).

GCC reports individual compiled frames, not peak runtime stack. Track unbounded
frames separately and check cycles visible in the optimized first-party graph;
indirect calls, assembly and prebuilt libraries still need manual review.
"""
from collections import Counter, defaultdict
from pathlib import Path
import re
import sys

HERE = Path(__file__).parent


def normalize(path):
    path = Path(path).resolve().as_posix()
    path = path.removeprefix(str(Path.cwd()) + "/")
    path = re.sub(r"^.*?/packages/framework-arduinoespressif8266/", "framework/", path)
    # Third-party libraries keep one name whether PlatformIO installs them or they are vendored and
    # patched in lib/ (lib/PATCHES.md). Only IotaWatt/ warnings are first-party and gated.
    path = re.sub(r"^lib/(ESPAsyncTCP|asyncHTTPrequest)/", r"vendor/\1/", path)
    return re.sub(r"^\.pio/libdeps/[^/]+/", "vendor/", path)


def warnings(log):
    # Collapse repeated includes at the same location, then drop coordinates.
    # Retain the source statement and multiplicity so a second copy still fails.
    sites = set()
    for line in log.splitlines():
        match = re.match(r"(.+?):(\d+)(?::(\d+))?: warning:\s*(.*)", line)
        if match:
            path, row, col, message = match.groups()
            path = normalize(path)
            if path.startswith("IotaWatt/"):
                statement = Path(path).read_text(encoding="utf-8").splitlines()[int(row) - 1].strip()
                message += " | " + statement
            sites.add((path + ": " + message, row, col))
    return Counter(key for key, _, _ in sites)


def symbol(obj, location, function):
    # Xtensa GCC can truncate a variadic .su signature to ")". Recover
    # the linker name from this object's .ci, never from a path alone.
    if function != ")":
        return function
    site = location.rsplit(":", 1)[0]
    names = re.findall(r'^node: \{ title: "([^"]+)" label: "\)\\n' + re.escape(site) + '"',
                       obj.with_suffix(".ci").read_text(), re.M)
    if len(names) != 1:
        raise ValueError(f"ambiguous stack symbol: {location}")
    return names[0]


def frames(build, limits=()):
    usage = {}
    for obj in build.rglob("*.o"):
        if obj.name.endswith(".S.o"):
            continue
        for line in obj.with_suffix(".su").read_text().splitlines():
            location, size, kind = line.split("\t")
            path, function = re.split(r":\d+:\d+:", location, maxsplit=1)
            size = int(size)
            key = f"{kind} {normalize(path)}: {symbol(obj, location, function)}"
            if size > 512 or kind == "dynamic" or key in limits:
                usage[key] = max(size, usage.get(key, 0))
    if not usage:
        raise ValueError("missing stack data")
    return usage


def recursion(build):
    graph = defaultdict(set)
    functions = {}
    for obj in (build / "src").rglob("*.o"):
        for line in obj.with_suffix(".ci").read_text().splitlines():
            # GCC emits the destructor as D2 but calls its D1 alias (e.g. ~req).
            line = line.replace("D1Ev\"", "D2Ev\"")
            node = re.match(r'node: \{ title: "([^"]+)" label: "(.*)\\n(IotaWatt/.*?):\d+:\d+"', line)
            # A later object can repeat a header declaration. Prefer the
            # implementation site so the key matches .su regardless of order.
            if node and (node[1] not in functions or node[3].endswith(".cpp")):
                functions[node[1]] = f"{node[3]}: {node[2]}"
            edge = re.match(r'edge: \{ sourcename: "([^"]+)" targetname: "([^"]+)"', line)
            if edge:
                graph[edge[1]].add(edge[2])
    if not functions or not graph:
        raise ValueError("missing GCC call graph")
    for start, name in functions.items():
        pending = [start]
        seen = set()
        while pending:
            current = pending.pop()
            if start in graph[current]:
                yield name
                break
            seen.add(current)
            pending.extend(graph[current] - seen)


def check(build, log):
    if "Compiling " not in log or "SUCCESS" not in log:
        raise ValueError("expected a fresh, successful device build")
    baseline = Counter((HERE / "warnings.txt").read_text().splitlines())
    actual = warnings(log)
    limits = {}
    for line in (HERE / "stack.txt").read_text().splitlines():
        if line.startswith("#"):
            continue
        size, key = line.split(" ", 1)
        limits[key] = int(size)
    allowed = {line for line in (HERE / "recursive.txt").read_text().splitlines() if not line.startswith("#")}
    problems = []
    if not actual:
        problems.append("no warning sites parsed from fresh build")
    for label, delta in (("new", actual - baseline), ("stale", baseline - actual)):
        for warning in delta.elements():
            if warning.startswith("IotaWatt/"):
                problems.append(f"{label} warning: {warning}")
    measured = frames(build, limits)
    for key, size in sorted(measured.items(), key=lambda pair: -pair[1]):
        print(size, key)
        if size > limits.get(key, -1):
            problems.append(f"stack: {size} {key}")
    for name in sorted(set(recursion(build))):
        print("recursive:", name)
        if name not in allowed:
            problems.append("new recursion: " + name)
        elif "static " + name not in measured:
            problems.append("unmeasured recursion: " + name)
    print(f"{build.name}: {sum(actual.values())} warning sites including dependencies")
    if problems:
        raise SystemExit("\n".join(problems))


if __name__ == "__main__":
    check(Path(".pio/build") / sys.argv[1], Path(sys.argv[2]).read_text())
