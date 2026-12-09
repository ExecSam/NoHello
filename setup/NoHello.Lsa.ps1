<#
.SYNOPSIS
    NoHello native helpers (dot-source this file): LSA private data + LogonUser validation
    + delete-on-reboot. Used by Install-NoHello.ps1 and Uninstall-NoHello.ps1.

.DESCRIPTION
    The account password is never turned into a managed [string]. It goes
    SecureString -> unmanaged UTF-16 buffer (Marshal.SecureStringToGlobalAllocUnicode)
    -> LogonUserW / LsaStorePrivateData, and the buffer is zeroed and freed afterwards
    (Marshal.ZeroFreeGlobalAllocUnicode).

    LSA secret name: L$NoHello_Password ("L$" prefix = local secret, readable only by
    SYSTEM / holders of POLICY_GET_PRIVATE_INFORMATION, i.e. admins via LsaRetrievePrivateData).
    Opening the policy for secret access requires elevation; non-admin callers get
    a clean Win32 error 5 (access denied) exception.
#>

# (no Set-StrictMode here: dot-sourcing would change the caller's strict mode)

$script:NoHelloSecretName = 'L$NoHello_Password'

if (-not ('NoHello.Native' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;

namespace NoHello
{
    public static class Native
    {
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

        private const uint POLICY_GET_PRIVATE_INFORMATION = 0x00000004;
        private const uint POLICY_CREATE_SECRET           = 0x00000020;
        private const uint STATUS_OBJECT_NAME_NOT_FOUND   = 0xC0000034;

        public const int LOGON32_LOGON_INTERACTIVE = 2;
        public const int LOGON32_PROVIDER_DEFAULT  = 0;
        private const int MOVEFILE_DELAY_UNTIL_REBOOT = 0x4;

        [DllImport("advapi32.dll")]
        private static extern uint LsaOpenPolicy(IntPtr systemName, ref LSA_OBJECT_ATTRIBUTES objectAttributes, uint desiredAccess, out IntPtr policyHandle);

        [DllImport("advapi32.dll")]
        private static extern uint LsaStorePrivateData(IntPtr policyHandle, ref LSA_UNICODE_STRING keyName, IntPtr privateData);

        [DllImport("advapi32.dll")]
        private static extern uint LsaRetrievePrivateData(IntPtr policyHandle, ref LSA_UNICODE_STRING keyName, out IntPtr privateData);

        [DllImport("advapi32.dll")]
        private static extern uint LsaClose(IntPtr objectHandle);

        [DllImport("advapi32.dll")]
        private static extern uint LsaFreeMemory(IntPtr buffer);

        [DllImport("advapi32.dll")]
        private static extern int LsaNtStatusToWinError(uint status);

        [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern bool LogonUserW(string userName, string domain, IntPtr password, int logonType, int logonProvider, out IntPtr token);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool CloseHandle(IntPtr handle);

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern bool MoveFileExW(string existingFileName, string newFileName, int flags);

        private static void Check(uint status, string what)
        {
            if (status != 0)
            {
                int win = LsaNtStatusToWinError(status);
                throw new Win32Exception(win, what + " failed: " + new Win32Exception(win).Message + " (NTSTATUS 0x" + status.ToString("X8") + ")");
            }
        }

        private static IntPtr OpenPolicy(uint access)
        {
            LSA_OBJECT_ATTRIBUTES oa = new LSA_OBJECT_ATTRIBUTES();
            oa.Length = Marshal.SizeOf(typeof(LSA_OBJECT_ATTRIBUTES));
            IntPtr h;
            Check(LsaOpenPolicy(IntPtr.Zero, ref oa, access, out h), "LsaOpenPolicy");
            return h;
        }

        private static LSA_UNICODE_STRING MakeKey(string name, out IntPtr mem)
        {
            mem = Marshal.StringToHGlobalUni(name);
            LSA_UNICODE_STRING s = new LSA_UNICODE_STRING();
            s.Buffer = mem;
            s.Length = (ushort)(name.Length * 2);
            s.MaximumLength = (ushort)(name.Length * 2);
            return s;
        }

        /// <summary>Validate credentials. password = unmanaged NUL-terminated UTF-16 buffer.
        /// Returns 0 on success, otherwise the Win32 error (1326 = bad user/password).</summary>
        public static int ValidateLogon(string user, string domain, IntPtr password)
        {
            IntPtr token;
            if (LogonUserW(user, domain, password, LOGON32_LOGON_INTERACTIVE, LOGON32_PROVIDER_DEFAULT, out token))
            {
                CloseHandle(token);
                return 0;
            }
            return Marshal.GetLastWin32Error();
        }

        /// <summary>Store secret. password = unmanaged UTF-16 buffer, charCount chars (no NUL counted).
        /// password == IntPtr.Zero deletes the secret (missing secret is not an error).</summary>
        public static void StorePrivateData(string keyName, IntPtr password, int charCount)
        {
            if (password != IntPtr.Zero && (charCount <= 0 || charCount > 32767))
                throw new ArgumentOutOfRangeException("charCount");
            IntPtr policy = OpenPolicy(POLICY_CREATE_SECRET);
            IntPtr keyMem = IntPtr.Zero;
            IntPtr dataStruct = IntPtr.Zero;
            try
            {
                LSA_UNICODE_STRING key = MakeKey(keyName, out keyMem);
                if (password != IntPtr.Zero)
                {
                    LSA_UNICODE_STRING data = new LSA_UNICODE_STRING();
                    data.Buffer = password;
                    data.Length = (ushort)(charCount * 2);
                    data.MaximumLength = (ushort)(charCount * 2);
                    dataStruct = Marshal.AllocHGlobal(Marshal.SizeOf(typeof(LSA_UNICODE_STRING)));
                    Marshal.StructureToPtr(data, dataStruct, false);
                }
                uint st = LsaStorePrivateData(policy, ref key, dataStruct);
                if (password == IntPtr.Zero && st == STATUS_OBJECT_NAME_NOT_FOUND) return;
                Check(st, "LsaStorePrivateData");
            }
            finally
            {
                if (dataStruct != IntPtr.Zero) Marshal.FreeHGlobal(dataStruct);
                if (keyMem != IntPtr.Zero) Marshal.FreeHGlobal(keyMem);
                LsaClose(policy);
            }
        }

        /// <summary>Returns the stored secret length in characters, or -1 if absent.
        /// The secret bytes are zeroed before being freed and never returned.</summary>
        public static int GetPrivateDataLength(string keyName)
        {
            IntPtr policy = OpenPolicy(POLICY_GET_PRIVATE_INFORMATION);
            IntPtr keyMem = IntPtr.Zero;
            IntPtr data = IntPtr.Zero;
            try
            {
                LSA_UNICODE_STRING key = MakeKey(keyName, out keyMem);
                uint st = LsaRetrievePrivateData(policy, ref key, out data);
                if (st == STATUS_OBJECT_NAME_NOT_FOUND) return -1;
                Check(st, "LsaRetrievePrivateData");
                if (data == IntPtr.Zero) return -1;
                LSA_UNICODE_STRING s = (LSA_UNICODE_STRING)Marshal.PtrToStructure(data, typeof(LSA_UNICODE_STRING));
                if (s.Buffer != IntPtr.Zero)
                    for (int i = 0; i < s.MaximumLength; i++) Marshal.WriteByte(s.Buffer, i, 0);
                return s.Length / 2;
            }
            finally
            {
                if (data != IntPtr.Zero) LsaFreeMemory(data);
                if (keyMem != IntPtr.Zero) Marshal.FreeHGlobal(keyMem);
                LsaClose(policy);
            }
        }

        /// <summary>Schedule a file or (empty) directory for deletion at next reboot. Requires admin.</summary>
        public static void DeleteOnReboot(string path)
        {
            if (!MoveFileExW(path, null, MOVEFILE_DELAY_UNTIL_REBOOT))
                throw new Win32Exception(Marshal.GetLastWin32Error(), "MoveFileEx(DELAY_UNTIL_REBOOT) failed for " + path);
        }
    }
}
'@
}

function Invoke-WithUnmanagedPassword {
    # Runs $Action with (IntPtr buffer, int charCount); always zeroes + frees the buffer.
    param(
        [Parameter(Mandatory)][System.Security.SecureString]$Password,
        [Parameter(Mandatory)][scriptblock]$Action
    )
    $ptr = [IntPtr]::Zero
    try {
        $ptr = [System.Runtime.InteropServices.Marshal]::SecureStringToGlobalAllocUnicode($Password)
        & $Action $ptr $Password.Length
    }
    finally {
        if ($ptr -ne [IntPtr]::Zero) { [System.Runtime.InteropServices.Marshal]::ZeroFreeGlobalAllocUnicode($ptr) }
    }
}

function Test-NoHelloCredential {
    <# Returns 0 if user/password are valid for an interactive logon, else the Win32 error code. #>
    [CmdletBinding()]
    [OutputType([int])]
    param(
        [Parameter(Mandatory)][string]$User,
        [Parameter(Mandatory)][string]$Domain,
        [Parameter(Mandatory)][System.Security.SecureString]$Password
    )
    $ptr = [IntPtr]::Zero
    try {
        $ptr = [System.Runtime.InteropServices.Marshal]::SecureStringToGlobalAllocUnicode($Password)
        [NoHello.Native]::ValidateLogon($User, $Domain, $ptr)
    }
    finally {
        if ($ptr -ne [IntPtr]::Zero) { [System.Runtime.InteropServices.Marshal]::ZeroFreeGlobalAllocUnicode($ptr) }
    }
}

function Set-NoHelloLsaSecret {
    <# Stores the password as LSA private data L$NoHello_Password (UTF-16, no terminator). Admin only. #>
    [CmdletBinding(SupportsShouldProcess)]
    param([Parameter(Mandatory)][System.Security.SecureString]$Password)
    if ($Password.Length -eq 0) { throw 'Refusing to store an empty password.' }
    if ($PSCmdlet.ShouldProcess($script:NoHelloSecretName, 'LsaStorePrivateData')) {
        Invoke-WithUnmanagedPassword -Password $Password -Action {
            param($p, $n)
            [NoHello.Native]::StorePrivateData($script:NoHelloSecretName, $p, $n)
        }
    }
}

function Remove-NoHelloLsaSecret {
    <# Deletes L$NoHello_Password. No error if it does not exist. Admin only. #>
    [CmdletBinding(SupportsShouldProcess)]
    param()
    if ($PSCmdlet.ShouldProcess($script:NoHelloSecretName, 'Delete LSA private data')) {
        [NoHello.Native]::StorePrivateData($script:NoHelloSecretName, [IntPtr]::Zero, 0)
    }
}

function Test-NoHelloLsaSecret {
    <# $true if L$NoHello_Password exists and is non-empty. Never returns the secret. Admin only. #>
    [CmdletBinding()]
    [OutputType([bool])]
    param()
    [NoHello.Native]::GetPrivateDataLength($script:NoHelloSecretName) -gt 0
}
