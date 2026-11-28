// SPDX-License-Identifier: GPL-3.0-or-later
// The C# helpers of scripts/installer_window.ps1 (the installer window of Install SSBU.bat), compiled by it with
// Add-Type -Path. (fix/setup-0279) In their own file since 0.2.79: they were inline in the .ps1, and an antivirus
// (Windows Defender on one PC, 28/11/2026) quarantined installer_window.ps1 while the launcher unpacked SSBU Arena.
// What is here: the DPI and title-bar calls of the window, and SsbuProc, which runs
// the setup's own Python scripts with their output read line by line.
using System;
using System.Collections.Concurrent;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

public static class SsbuNative {
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [DllImport("dwmapi.dll")] public static extern int DwmSetWindowAttribute(IntPtr h, int a, ref int v, int s);
}

// Runs one process with redirected output. The data-received handlers are C# (a PowerShell script block cannot run on the
// thread-pool threads these events come from); lines are queued and the window drains the queue with a Timer.
public class SsbuProc {
    public ConcurrentQueue<string> Lines;
    public StringBuilder Output = new StringBuilder();     // capture mode: the whole stdout
    public StringBuilder ErrorText = new StringBuilder();  // capture mode: the whole stderr
    public volatile bool Done;
    public int ExitCode = -1;
    public int Pid;
    public string StartError = "";
    bool capture;
    Process p;

    public SsbuProc(ConcurrentQueue<string> q, bool captureMode) { Lines = q; capture = captureMode; }

    public bool Start(string exe, string args, string cwd) {
        try {
            ProcessStartInfo psi = new ProcessStartInfo(exe, args);
            psi.WorkingDirectory = cwd;
            psi.UseShellExecute = false;
            psi.CreateNoWindow = true;
            psi.RedirectStandardOutput = true;
            psi.RedirectStandardError = true;
            psi.StandardOutputEncoding = Encoding.UTF8;
            psi.StandardErrorEncoding = Encoding.UTF8;
            psi.EnvironmentVariables["PYTHONIOENCODING"] = "utf-8";
            psi.EnvironmentVariables["PYTHONUTF8"] = "1";
            psi.EnvironmentVariables["PYTHONUNBUFFERED"] = "1";
            p = new Process();
            p.StartInfo = psi;
            p.OutputDataReceived += delegate(object s, DataReceivedEventArgs e) {
                if (e.Data == null) return;
                if (capture) { lock (Output) { Output.AppendLine(e.Data); } } else { Lines.Enqueue(e.Data); }
            };
            p.ErrorDataReceived += delegate(object s, DataReceivedEventArgs e) {
                if (e.Data == null) return;
                if (capture) { lock (ErrorText) { ErrorText.AppendLine(e.Data); } } else { Lines.Enqueue(e.Data); }
            };
            p.Start();
            Pid = p.Id;
            p.BeginOutputReadLine();
            p.BeginErrorReadLine();
            Thread t = new Thread(delegate() {
                try { p.WaitForExit(); ExitCode = p.ExitCode; } catch (Exception) { }
                Done = true;
            });
            t.IsBackground = true;
            t.Start();
            return true;
        } catch (Exception ex) {
            StartError = ex.Message;
            Done = true;
            return false;
        }
    }

    public string GetOutput() { lock (Output) { return Output.ToString(); } }
    public string GetErrorText() { lock (ErrorText) { return ErrorText.ToString(); } }

    // Stops ONLY the process tree this object started, by its PID (never by name).
    public void Kill() {
        if (Pid <= 0 || Done) return;
        try {
            ProcessStartInfo k = new ProcessStartInfo("taskkill.exe", "/PID " + Pid + " /T /F");
            k.CreateNoWindow = true;
            k.UseShellExecute = false;
            Process kp = Process.Start(k);
            if (kp != null) kp.WaitForExit(15000);
        } catch (Exception) { }
    }
}
