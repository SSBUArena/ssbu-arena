// SPDX-License-Identifier: GPL-3.0-or-later
// (make-save) A process the launcher starts hidden (Core.MakeSave: the game making the player's save, no window) must not outlive the
// launcher: closed, killed from the Task Manager or crashed, a hidden game left behind would hold the save folder and make the next
// PLAY say "The game is already open" with nothing to see. Windows ends every process of a job object with
// JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE when the job's last handle closes, which happens when the launcher's process ends, however.
// The visible game of PLAY is NOT put in it (the launcher may be closed while the game runs).
using System;
using System.Diagnostics;
using System.Runtime.InteropServices;

namespace Arena
{
    public static class KillOnExit
    {
        static IntPtr job = IntPtr.Zero;
        static readonly object gate = new object();

        /// <summary>the process ends with this one (true), or could not be tied to it (false: the caller still kills it itself)</summary>
        public static bool Add(Process p)
        {
            try
            {
                lock (gate)
                {
                    if (job == IntPtr.Zero)
                    {
                        var h = CreateJobObject(IntPtr.Zero, null);
                        if (h == IntPtr.Zero) return false;
                        var info = new JOBOBJECT_EXTENDED_LIMIT_INFORMATION();
                        info.BasicLimitInformation.LimitFlags = 0x2000;      // JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
                        int len = Marshal.SizeOf(typeof(JOBOBJECT_EXTENDED_LIMIT_INFORMATION));
                        IntPtr ptr = Marshal.AllocHGlobal(len);
                        try
                        {
                            Marshal.StructureToPtr(info, ptr, false);
                            if (!SetInformationJobObject(h, 9, ptr, (uint)len)) { CloseHandle(h); return false; }      // JobObjectExtendedLimitInformation
                        }
                        finally { Marshal.FreeHGlobal(ptr); }
                        job = h;
                    }
                    return AssignProcessToJobObject(job, p.Handle);
                }
            }
            catch { return false; }
        }

        /// <summary>(tests) closes the job: every process in it ends now, as when the launcher's process ends</summary>
        public static void CloseForTest()
        {
            lock (gate) { if (job != IntPtr.Zero) { CloseHandle(job); job = IntPtr.Zero; } }
        }

        [StructLayout(LayoutKind.Sequential)]
        struct JOBOBJECT_BASIC_LIMIT_INFORMATION
        {
            public long PerProcessUserTimeLimit, PerJobUserTimeLimit;
            public uint LimitFlags;
            public UIntPtr MinimumWorkingSetSize, MaximumWorkingSetSize;
            public uint ActiveProcessLimit;
            public UIntPtr Affinity;
            public uint PriorityClass, SchedulingClass;
        }

        [StructLayout(LayoutKind.Sequential)]
        struct IO_COUNTERS { public ulong a, b, c, d, e, f; }

        [StructLayout(LayoutKind.Sequential)]
        struct JOBOBJECT_EXTENDED_LIMIT_INFORMATION
        {
            public JOBOBJECT_BASIC_LIMIT_INFORMATION BasicLimitInformation;
            public IO_COUNTERS IoInfo;
            public UIntPtr ProcessMemoryLimit, JobMemoryLimit, PeakProcessMemoryUsed, PeakJobMemoryUsed;
        }

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern IntPtr CreateJobObject(IntPtr a, string name);
        [DllImport("kernel32.dll")] static extern bool SetInformationJobObject(IntPtr job, int cls, IntPtr info, uint len);
        [DllImport("kernel32.dll")] static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);
        [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
    }
}
