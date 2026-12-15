# Compile samplePower.cpp at -O2 instead of -Os so the split-Q24 integer phase
# kernels avoid GCC's function-level optimize("O2") attribute while keeping the
# rest of the firmware size-optimized.
Import("env")

_o2_matches = []


def _sample_power_o2(env, node):
    flags = [f for f in env["CCFLAGS"] if f != "-Os"] + ["-O2"]
    if "-Os" in flags or "-O2" not in flags:
        raise RuntimeError("sample_power_o2: expected -O2 without -Os for %s" % node)
    _o2_matches.append(str(node))
    return env.Object(node, CCFLAGS=flags)


def _check_o2_applied(target, source, env):
    if len(_o2_matches) != 1 or not _o2_matches[0].endswith("samplePower.cpp"):
        raise RuntimeError(
            "sample_power_o2: expected exactly one match for samplePower.cpp, got %r"
            % (_o2_matches,)
        )


env.AddBuildMiddleware(_sample_power_o2, "*/samplePower.cpp")
env.AddPostAction(
    "checkprogsize",
    env.VerboseAction(_check_o2_applied, "Verifying -O2 on samplePower.cpp (scripts/sample_power_o2.py)"),
)
