// SPDX-License-Identifier: GPL-3.0-or-later
// (fix/0290-install) the private Python of the setup made by the launcher itself, as scripts\bootstrap.ps1's Install-Private does:
// python.org's embeddable package and pip's wheel, each checked against its SHA-256, site-packages on, the script-folder .pth
// line, then pip install -r requirements.txt and the import check. Used when bootstrap.ps1 is not there (Microsoft Defender
// quarantined it: "Unpacking scripts/bootstrap.ps1: ... contains a virus", 0.2.89) or PowerShell could not run it (a command
// missing on the PC: "CommandNotFoundException"). The pins are bootstrap.ps1's (arena_tests SacTests checks they match).
// SSBU_ARENA_NATIVE_PYTHON=0: none of this (as 0.2.89: bootstrap.ps1 only).
using System;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Net;
using System.Security.Cryptography;
using System.Text;

namespace Arena
{
    public static class PythonSetup
    {
        public const string PyVersion = "3.13.16";
        public const string EmbedUrl = "https://www.python.org/ftp/python/" + PyVersion + "/python-" + PyVersion + "-embed-amd64.zip";
        public const string EmbedSha = "97dae5274cc54867065e8d5a3226e48c35017ed332a0fdb0e27d5b5821961297";
        public const string PipName = "pip-26.2.1-py3-none-any.whl";
        public const string PipUrl = "https://files.pythonhosted.org/packages/f3/6e/1736e5b4ae2b778ef2f81c47d797de9f891d4d8acb047a24ca37a60294dd/pip-26.2.1-py3-none-any.whl";
        public const string PipSha = "71138adf1f4ca900cdb7d289c21b7494329f2332b6d85f0e1c42108c0384ed3e";
        public const string ImportCheck = "import numpy, lz4, zstandard, PIL, unicorn, capstone, Crypto";
        public const string ScriptDirPth =
            "import sys, os; a = sys.argv[0] if sys.argv else ''; (a and os.path.isfile(a) and sys.path.insert(0, os.path.dirname(os.path.abspath(a))))";

        public static bool On => Environment.GetEnvironmentVariable("SSBU_ARENA_NATIVE_PYTHON") != "0";

        static PythonSetup() { ServicePointManager.SecurityProtocol |= SecurityProtocolType.Tls12; }

        /// <summary>"import site" switched on in pythonXY._pth (its "#import site" line), as bootstrap.ps1 does</summary>
        public static string EnableSite(string pth) =>
            string.Join("\r\n", pth.Replace("\r\n", "\n").Split('\n').Select(l => System.Text.RegularExpressions.Regex.Replace(l, @"^\s*#\s*import site", "import site")));

        public static string Sha256(string file)
        {
            using (var h = SHA256.Create()) using (var s = File.OpenRead(file)) return string.Concat(h.ComputeHash(s).Select(x => x.ToString("x2")));
        }

        static void Verified(string url, string file, string sha, Action<string> line)
        {
            if (File.Exists(file)) { if (Sha256(file) == sha) return; File.Delete(file); }
            line?.Invoke("Downloading " + url);
            string part = file + ".part";
            using (var w = new WebClient()) w.DownloadFile(url, part);
            string got = Sha256(part);
            if (got != sha) { try { File.Delete(part); } catch { } throw new InvalidDataException("SHA-256 mismatch for " + Path.GetFileName(file) + ": got " + got); }
            if (File.Exists(file)) File.Delete(file);
            File.Move(part, file);
        }

        static int Run(string exe, string args, string cwd, Action<string> line)
        {
            var psi = new ProcessStartInfo(exe, args)
            {
                WorkingDirectory = cwd, UseShellExecute = false, CreateNoWindow = true,
                RedirectStandardOutput = true, RedirectStandardError = true, StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8,
            };
            ProcessEnv.Set(psi, "PYTHONIOENCODING", "utf-8");
            using (var p = new Process { StartInfo = psi })
            {
                DataReceivedEventHandler h = (s, e) => { if (e.Data != null) line?.Invoke(e.Data); };
                p.OutputDataReceived += h; p.ErrorDataReceived += h;
                p.Start(); p.BeginOutputReadLine(); p.BeginErrorReadLine();
                p.WaitForExit();
                return p.ExitCode;
            }
        }

        /// <summary>(0.2.96) python.exe starts and imports every package the setup needs. A first setup cut after Python was unpacked (no
        /// connection, the PC switched off, an antivirus) left a Python without them, taken as good at every later try: "No module named
        /// 'Crypto'" at the check of OpenSmash's files with "Save disk space" on (Code 11, 0.2.95).</summary>
        public static bool Works(string root, string py)
        {
            try { return Run(py, "-c \"" + ImportCheck + "\"", root, null) == 0; }
            catch { return false; }
        }

        /// <summary>the private Python in root\deps\python with requirements.txt's packages; build\python_path.txt written. Blocks;
        /// returns python.exe or throws with the reason.</summary>
        public static string Prepare(string root, Action<string> line)
        {
            string dl = Path.Combine(root, @"build\downloads"), deps = Path.Combine(root, @"deps\python"), py = Path.Combine(deps, "python.exe");
            Directory.CreateDirectory(dl);
            if (File.Exists(py) && Works(root, py)) { WritePath(root, py); return py; }
            if (!File.Exists(py))
            {
                string zip = Path.Combine(dl, "python-" + PyVersion + "-embed-amd64.zip");
                Verified(EmbedUrl, zip, EmbedSha, line);
                if (Directory.Exists(deps)) Directory.Delete(deps, true);
                Directory.CreateDirectory(deps);
                ZipFile.ExtractToDirectory(zip, deps);
            }
            string pth = Directory.GetFiles(deps, "python*._pth").FirstOrDefault() ?? throw new InvalidDataException("python._pth not found in the embeddable package");
            File.WriteAllText(pth, EnableSite(File.ReadAllText(pth)), Encoding.ASCII);
            string whl = Path.Combine(dl, PipName);
            Verified(PipUrl, whl, PipSha, line);
            line?.Invoke("Installing pip and the Python packages (about 100 MB) ...");
            string site = Path.Combine(deps, @"Lib\site-packages");
            Directory.CreateDirectory(site);
            using (var z = ZipFile.OpenRead(whl))
                foreach (var e in z.Entries)
                {
                    if (e.FullName.EndsWith("/")) continue;
                    string dst = Path.GetFullPath(Path.Combine(site, e.FullName.Replace('/', '\\')));
                    if (!dst.StartsWith(Path.GetFullPath(site) + "\\", StringComparison.OrdinalIgnoreCase)) throw new InvalidDataException("unsafe path in pip's wheel: " + e.FullName);
                    Directory.CreateDirectory(Path.GetDirectoryName(dst));
                    e.ExtractToFile(dst, true);
                }
            File.WriteAllText(Path.Combine(site, "ssbu_scriptdir.pth"), ScriptDirPth + "\r\n", Encoding.ASCII);
            int c = Run(py, "-m pip --version", root, line);
            if (c != 0) throw new InvalidOperationException("pip could not be installed (code " + c + ")");
            string install = "-m pip install --only-binary=:all: --no-warn-script-location --disable-pip-version-check -r \"" + Path.Combine(root, "requirements.txt") + "\"";
            c = Run(py, install, root, line);
            if (c != 0) throw new InvalidOperationException("pip install -r requirements.txt failed (code " + c + ")");
            // (0.2.96) a package whose files are gone and whose record is still there is "already satisfied" for pip: put back whole, once
            if (!Works(root, py) && (c = Run(py, install + " --force-reinstall", root, line)) != 0)
                throw new InvalidOperationException("pip install --force-reinstall -r requirements.txt failed (code " + c + ")");
            if (Run(py, "-c \"" + ImportCheck + "\"", root, line) != 0) throw new InvalidOperationException("the private Python does not import its packages");
            WritePath(root, py);
            return py;
        }

        static void WritePath(string root, string py)
        {
            Directory.CreateDirectory(Path.Combine(root, "build"));
            File.WriteAllText(Path.Combine(root, @"build\python_path.txt"), py + "\r\n", Encoding.ASCII);
        }

        /// <summary>what to tell the player when an antivirus took scripts\bootstrap.ps1 (it is SSBU Arena's own script, not a virus)</summary>
        public static string RestoreHint(string root) =>
            "Microsoft Defender or another antivirus may have removed " + Path.Combine(root, @"scripts\bootstrap.ps1") + " (a false positive: it only downloads " +
            "Python from python.org). To get it back: Windows Security > Virus & threat protection > Protection history, choose the item and " +
            "Actions > Restore (or Allow on device), then press Retry.";
    }
}
