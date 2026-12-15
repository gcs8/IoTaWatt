# Compile samplePower.cpp at -O2 instead of -Os so the split-Q24 integer phase
# kernels avoid GCC's function-level optimize("O2") attribute while keeping the
# rest of the firmware size-optimized.
Import("env")


def _sample_power_o2(env, node):
    flags = [f for f in env["CCFLAGS"] if f != "-Os"] + ["-O2"]
    return env.Object(node, CCFLAGS=flags)


env.AddBuildMiddleware(_sample_power_o2, "*/samplePower.cpp")
