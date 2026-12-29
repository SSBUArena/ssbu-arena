// SPDX-License-Identifier: GPL-3.0-or-later
// Python's own downloads (install.py, update.py) on a PC whose Windows still holds the old "ISRG Root X2" signed by
// "ISRG Root X1", over since 15/09/2025, and not the good one: Python takes the old one and refuses github.com
// ("certificate has expired", 28/12/2026). The scripts of an older release cannot be changed before they have updated
// themselves, so the Python started here is given Let's Encrypt's two roots in a file (SSL_CERT_FILE): OpenSSL ADDS them to
// Windows' certificates and prefers the ones that are not over. Certificates are still checked; Windows' store is not touched.
// isrg_roots.pem: https://letsencrypt.org/certs/isrgrootx1.pem and isrg-root-x2.pem (29/12/2026), inside this exe.
using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;

namespace Arena
{
    public static class PythonRoots
    {
        public const string Variable = "SSL_CERT_FILE", Sha256 = "0cd98d2dd7a71afe5e2e93673933f15254c5a41a9be4682f27ec582e72c52ce0";

        static string Hash(byte[] b) { using (var h = SHA256.Create()) return string.Concat(h.ComputeHash(b).Select(x => x.ToString("x2"))); }

        /// <summary>the two roots written to file (again only when it is not them), or null when that is not possible</summary>
        public static string Write(string file)
        {
            try
            {
                if (File.Exists(file) && Hash(File.ReadAllBytes(file)) == Sha256) return file;
                byte[] pem;
                using (var s = Assembly.GetExecutingAssembly().GetManifestResourceStream("isrg_roots.pem"))
                using (var m = new MemoryStream()) { s.CopyTo(m); pem = m.ToArray(); }
                if (Hash(pem) != Sha256) return null;
                Directory.CreateDirectory(Path.GetDirectoryName(file));
                File.WriteAllBytes(file, pem);
                return file;
            }
            catch { return null; }
        }

        /// <summary>file as Python's OpenSSL can open it: it reads the variable in Windows' code page, so a folder with letters that are not
        /// in it (a Japanese name on an Italian Windows) is left to the working directory, which is root for every script here</summary>
        static string Readable(string file, string root) =>
            Encoding.Default.GetString(Encoding.Default.GetBytes(file)) == file ? file : file.Substring(root.TrimEnd('\\', '/').Length + 1);

        /// <summary>psi (a script of root that downloads) finds the roots; a SSL_CERT_FILE of the player's own is left alone, and
        /// this program's own environment is not changed. Without the file it starts as before.</summary>
        public static void Give(ProcessStartInfo psi, string root)
        {
            if (root == null || !string.IsNullOrEmpty(Environment.GetEnvironmentVariable(Variable))) return;
            string f = Write(Path.Combine(root, "build", "isrg_roots.pem"));
            if (f != null) try { psi.EnvironmentVariables[Variable] = Readable(f, root); } catch (ArgumentException) { }
        }
    }
}
