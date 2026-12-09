using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Security;

namespace NoHello.Core
{
    internal static class Native
    {
        // ---------------------------------------------------------------- LogonUser
        private const int LOGON32_LOGON_INTERACTIVE = 2;
        private const int LOGON32_PROVIDER_DEFAULT = 0;

        [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern bool LogonUserW(string user, string domain, IntPtr password, int logonType, int provider, out IntPtr token);

        [DllImport("kernel32.dll", SetLastError = true)]
        public static extern bool CloseHandle(IntPtr h);

        /// <summary>Validates credentials. Returns 0 on success, else the Win32 error code.</summary>
        public static int ValidatePassword(string user, string domain, SecureString password)
        {
            var pw = IntPtr.Zero;
            try
            {
                pw = Marshal.SecureStringToGlobalAllocUnicode(password);
                if (LogonUserW(user, domain, pw, LOGON32_LOGON_INTERACTIVE, LOGON32_PROVIDER_DEFAULT, out var token))
                {
                    CloseHandle(token);
                    return 0;
                }
                return Marshal.GetLastWin32Error();
            }
            finally
            {
                if (pw != IntPtr.Zero) Marshal.ZeroFreeGlobalAllocUnicode(pw);
            }
        }

        // ---------------------------------------------------------------- LSA private data
        [StructLayout(LayoutKind.Sequential)]
        private struct LSA_UNICODE_STRING
        {
            public ushort Length;
            public ushort MaximumLength;
            public IntPtr Buffer;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct LSA_OBJECT_ATTRIBUTES
        {
            public int Length;
            public IntPtr RootDirectory;
            public IntPtr ObjectName;
            public uint Attributes;
            public IntPtr SecurityDescriptor;
            public IntPtr SecurityQualityOfService;
        }

        private const uint POLICY_CREATE_SECRET = 0x00000020;
        private const uint POLICY_GET_PRIVATE_INFORMATION = 0x00000004;

        [DllImport("advapi32.dll")]
        private static extern uint LsaOpenPolicy(IntPtr systemName, ref LSA_OBJECT_ATTRIBUTES attrs, uint access, out IntPtr policy);
        [DllImport("advapi32.dll")]
        private static extern uint LsaStorePrivateData(IntPtr policy, ref LSA_UNICODE_STRING key, IntPtr data);
        [DllImport("advapi32.dll")]
        private static extern uint LsaRetrievePrivateData(IntPtr policy, ref LSA_UNICODE_STRING key, out IntPtr data);
        [DllImport("advapi32.dll")]
        private static extern uint LsaClose(IntPtr policy);
        [DllImport("advapi32.dll")]
        private static extern uint LsaFreeMemory(IntPtr buffer);
        [DllImport("advapi32.dll")]
        private static extern int LsaNtStatusToWinError(uint status);

        [DllImport("kernel32.dll", EntryPoint = "RtlZeroMemory")]
        private static extern void ZeroMemory(IntPtr dest, IntPtr size);

        public const string SecretName = "L$NoHello_Password";

        private static IntPtr OpenPolicy(uint access)
        {
            var oa = new LSA_OBJECT_ATTRIBUTES { Length = Marshal.SizeOf(typeof(LSA_OBJECT_ATTRIBUTES)) };
            var st = LsaOpenPolicy(IntPtr.Zero, ref oa, access, out var policy);
            if (st != 0) throw new Win32Exception(LsaNtStatusToWinError(st));
            return policy;
        }

        /// <summary>Stores the password (UTF-16, no terminator) as LSA private data. Buffers are zeroed.</summary>
        public static void StoreSecret(SecureString password)
        {
            var pw = IntPtr.Zero;
            var keyBuf = Marshal.StringToHGlobalUni(SecretName);
            var dataPtr = IntPtr.Zero;
            var policy = IntPtr.Zero;
            try
            {
                pw = Marshal.SecureStringToGlobalAllocUnicode(password);
                var bytes = checked((ushort)(password.Length * 2));
                var key = new LSA_UNICODE_STRING { Length = (ushort)(SecretName.Length * 2), MaximumLength = (ushort)(SecretName.Length * 2 + 2), Buffer = keyBuf };
                var data = new LSA_UNICODE_STRING { Length = bytes, MaximumLength = bytes, Buffer = pw };
                dataPtr = Marshal.AllocHGlobal(Marshal.SizeOf(typeof(LSA_UNICODE_STRING)));
                Marshal.StructureToPtr(data, dataPtr, false);
                policy = OpenPolicy(POLICY_CREATE_SECRET);
                var st = LsaStorePrivateData(policy, ref key, dataPtr);
                if (st != 0) throw new Win32Exception(LsaNtStatusToWinError(st));
            }
            finally
            {
                if (policy != IntPtr.Zero) LsaClose(policy);
                if (dataPtr != IntPtr.Zero)
                {
                    ZeroMemory(dataPtr, (IntPtr)Marshal.SizeOf(typeof(LSA_UNICODE_STRING)));
                    Marshal.FreeHGlobal(dataPtr);
                }
                if (pw != IntPtr.Zero) Marshal.ZeroFreeGlobalAllocUnicode(pw);
                Marshal.FreeHGlobal(keyBuf);
            }
        }

        /// <summary>True when the secret exists. The value itself is zeroed and freed immediately.</summary>
        public static bool SecretExists()
        {
            var keyBuf = Marshal.StringToHGlobalUni(SecretName);
            var policy = IntPtr.Zero;
            try
            {
                policy = OpenPolicy(POLICY_GET_PRIVATE_INFORMATION);
                var key = new LSA_UNICODE_STRING { Length = (ushort)(SecretName.Length * 2), MaximumLength = (ushort)(SecretName.Length * 2 + 2), Buffer = keyBuf };
                var st = LsaRetrievePrivateData(policy, ref key, out var data);
                if (st != 0 || data == IntPtr.Zero) return false;
                var s = (LSA_UNICODE_STRING)Marshal.PtrToStructure(data, typeof(LSA_UNICODE_STRING));
                if (s.Buffer != IntPtr.Zero && s.Length > 0) ZeroMemory(s.Buffer, (IntPtr)s.Length);
                LsaFreeMemory(data);
                return s.Length > 0;
            }
            catch
            {
                return false;
            }
            finally
            {
                if (policy != IntPtr.Zero) LsaClose(policy);
                Marshal.FreeHGlobal(keyBuf);
            }
        }

        // ---------------------------------------------------------------- interactive session user
        private const int WTSUserName = 5, WTSDomainName = 7;
        private static readonly IntPtr WTS_CURRENT_SERVER_HANDLE = IntPtr.Zero;
        private const int WTS_CURRENT_SESSION = -1;

        [DllImport("wtsapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern bool WTSQuerySessionInformationW(IntPtr server, int sessionId, int infoClass, out IntPtr buffer, out int bytes);
        [DllImport("wtsapi32.dll")]
        private static extern void WTSFreeMemory(IntPtr p);

        private static string QuerySession(int cls)
        {
            if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, cls, out var buf, out _)) return null;
            try { return Marshal.PtrToStringUni(buf); } finally { WTSFreeMemory(buf); }
        }

        /// <summary>The user signed in to this desktop session (not the elevation account if they differ).</summary>
        public static (string user, string domain) InteractiveUser()
        {
            var u = QuerySession(WTSUserName);
            var d = QuerySession(WTSDomainName);
            if (string.IsNullOrEmpty(u)) { u = Environment.UserName; d = Environment.UserDomainName; }
            return (u, d);
        }

        // ---------------------------------------------------------------- job object (kill process tree)
        [StructLayout(LayoutKind.Sequential)]
        private struct JOBOBJECT_BASIC_LIMIT_INFORMATION
        {
            public long PerProcessUserTimeLimit, PerJobUserTimeLimit;
            public uint LimitFlags;
            public UIntPtr MinimumWorkingSetSize, MaximumWorkingSetSize;
            public uint ActiveProcessLimit;
            public UIntPtr Affinity;
            public uint PriorityClass, SchedulingClass;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct IO_COUNTERS { public ulong a, b, c, d, e, f; }

        [StructLayout(LayoutKind.Sequential)]
        private struct JOBOBJECT_EXTENDED_LIMIT_INFORMATION
        {
            public JOBOBJECT_BASIC_LIMIT_INFORMATION Basic;
            public IO_COUNTERS Io;
            public UIntPtr ProcessMemoryLimit, JobMemoryLimit, PeakProcessMemoryUsed, PeakJobMemoryUsed;
        }

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern IntPtr CreateJobObjectW(IntPtr attrs, string name);
        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool SetInformationJobObject(IntPtr job, int cls, ref JOBOBJECT_EXTENDED_LIMIT_INFORMATION info, int len);
        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);
        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool TerminateJobObject(IntPtr job, uint exitCode);

        /// <summary>Creates a kill-on-close job. Returns IntPtr.Zero on failure.</summary>
        public static IntPtr CreateKillOnCloseJob()
        {
            var job = CreateJobObjectW(IntPtr.Zero, null);
            if (job == IntPtr.Zero) return IntPtr.Zero;
            var info = new JOBOBJECT_EXTENDED_LIMIT_INFORMATION();
            info.Basic.LimitFlags = 0x2000; // JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
            if (!SetInformationJobObject(job, 9, ref info, Marshal.SizeOf(typeof(JOBOBJECT_EXTENDED_LIMIT_INFORMATION))))
            {
                CloseHandle(job);
                return IntPtr.Zero;
            }
            return job;
        }

        public static bool AssignToJob(IntPtr job, IntPtr process) => job != IntPtr.Zero && AssignProcessToJobObject(job, process);
        public static void KillJob(IntPtr job) { if (job != IntPtr.Zero) TerminateJobObject(job, 5); }
    }
}
