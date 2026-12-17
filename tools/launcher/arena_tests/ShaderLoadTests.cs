// SPDX-License-Identifier: GPL-3.0-or-later
// (fix/shader-load-auto) tests of tools/launcher/arena/ShaderLoadAuto.cs: shader_load = automatic from installed RAM and free commit.
namespace Arena.Tests
{
    static partial class Program
    {
        static void ShaderLoadTests()
        {
            Check(ShaderLoadAuto.Pick(8 * 1024, 40000) == "loading", "shader auto: 8 GB RAM -> loading, whatever is free");
            Check(ShaderLoadAuto.Pick(16 * 1024, 40000) == "loading", "shader auto: 16 GB RAM -> loading (as 0.2.19)");
            Check(ShaderLoadAuto.Pick(32 * 1024, 31000) == "start", "shader auto: 32 GB, 31 GB free -> start");
            Check(ShaderLoadAuto.Pick(32 * 1024, 18 * 1024) == "start", "shader auto: 18 GB free is enough");
            Check(ShaderLoadAuto.Pick(32 * 1024, 18 * 1024 - 1) == "loading", "shader auto: just under 18 GB free -> loading");
            Check(ShaderLoadAuto.Pick(32 * 1024, 9000) == "loading", "shader auto: 32 GB with 9 GB free (other programs) -> loading");
            Check(ShaderLoadAuto.Pick(32 * 1024, -1) == "start", "shader auto: free commit not known -> the RAM rule alone");
            Check(ShaderLoadAuto.Pick(-1, -1) == "start", "shader auto: nothing known -> start, as 0.2.19");
            Check(ShaderLoadAuto.Pick(-1, 9000) == "loading", "shader auto: RAM not known, little free -> loading");
            double f = ShaderLoadAuto.FreeCommitMb();
            Check(f > 0, "shader auto: this PC's free commit is read (" + (long)f + " MB)");
        }
    }
}
