// SPDX-License-Identifier: GPL-3.0-or-later
// tests of tools/launcher/arena/PythonRoots.cs: the file, whose certificates they are, and who is given it
using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Security.Cryptography.X509Certificates;
using System.Text;

namespace Arena.Tests
{
    static partial class Program
    {
        static void PythonRootsTests()
        {
            string root = Path.Combine(Tmp, "roots Mu\u00f1oz"), file = Path.Combine(root, "build", "isrg_roots.pem"), own = Environment.GetEnvironmentVariable(PythonRoots.Variable);
            Environment.SetEnvironmentVariable(PythonRoots.Variable, null);
            var psi = new ProcessStartInfo("python.exe") { UseShellExecute = false };
            PythonRoots.Give(psi, root);
            Check(psi.EnvironmentVariables[PythonRoots.Variable] == file && File.Exists(file), "roots: written in build\\, its path given to the child");
            string far = Path.Combine(Tmp, "roots \u65e5\u672c \u0633") + "\\";      // (Japanese and Arabic: no one code page has both)
            psi = new ProcessStartInfo("python.exe") { UseShellExecute = false };
            PythonRoots.Give(psi, far);
            Check(psi.EnvironmentVariables[PythonRoots.Variable] == (Encoding.Default.CodePage == 65001 ? far + @"build\isrg_roots.pem" : @"build\isrg_roots.pem") && File.Exists(far + @"build\isrg_roots.pem"),
                  "roots: a folder outside Windows' code page: the path from the working directory");
            Check(Environment.GetEnvironmentVariable(PythonRoots.Variable) == null, "roots: this program's own environment is not changed");
            var certs = File.ReadAllText(file).Split(new[] { "-----END CERTIFICATE-----" }, StringSplitOptions.None).Where(x => x.Contains("BEGIN"))
                .Select(x => new X509Certificate2(Encoding.ASCII.GetBytes(x.Trim() + "\n-----END CERTIFICATE-----\n"))).ToList();
            // (the fingerprints are SHA-1's: X509Certificate2.Thumbprint; the file's SHA-256 is checked by Write)
            Check(string.Join(" ", certs.Select(c => c.Thumbprint)) == "CABD2A79A1076A31F21D253635CB039D4329A5E8 BDB1B93CD5978D45C6261455F8DB95C75AD153AF",
                  "roots: ISRG Root X1 and X2 (" + string.Join(", ", certs.Select(c => c.GetNameInfo(X509NameType.SimpleName, false))) + ")");
            Check(certs.All(c => c.Subject == c.Issuer && c.NotAfter.Year >= 2035), "roots: signed by themselves, good until 2035 and later");
            File.WriteAllText(file, "cut");
            Check(PythonRoots.Write(file) == file && File.ReadAllText(file).Length > 2000, "roots: a damaged file is written again");
            Environment.SetEnvironmentVariable(PythonRoots.Variable, @"D:\mine.pem");
            psi = new ProcessStartInfo("python.exe") { UseShellExecute = false };
            PythonRoots.Give(psi, root);
            Check(psi.EnvironmentVariables[PythonRoots.Variable] == @"D:\mine.pem", "roots: the player's own SSL_CERT_FILE is left alone");
            Environment.SetEnvironmentVariable(PythonRoots.Variable, own);
        }
    }
}
