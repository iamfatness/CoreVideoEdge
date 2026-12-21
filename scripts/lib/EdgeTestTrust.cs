using System;
using System.Runtime.InteropServices;

// Authenticode policy status without relying on a localized error message.
public static class EdgeTestTrust {
    [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)]
    struct FileInfo {
        public uint size;
        [MarshalAs(UnmanagedType.LPWStr)] public string path;
        public IntPtr handle, subject;
    }
    [StructLayout(LayoutKind.Sequential)]
    struct Data {
        public uint size;
        public IntPtr policy, sip;
        public uint ui, revoke, choice;
        public IntPtr file;
        public uint action;
        public IntPtr state, url;
        public uint flags, context;
        public IntPtr settings;
    }
    [DllImport("wintrust.dll", ExactSpelling=true)]
    static extern int WinVerifyTrust(IntPtr hwnd, ref Guid action, ref Data data);
    public static int Verify(string path) {
        var action = new Guid("00AAC56B-CD44-11d0-8CC2-00C04FC295EE");
        var file = new FileInfo {size=(uint)Marshal.SizeOf(typeof(FileInfo)), path=path};
        var ptr = Marshal.AllocHGlobal((int)file.size);
        try {
            Marshal.StructureToPtr(file, ptr, false);
            var data = new Data {size=(uint)Marshal.SizeOf(typeof(Data)), ui=2, choice=1, file=ptr};
            return WinVerifyTrust(new IntPtr(-1), ref action, ref data);
        } finally {
            Marshal.DestroyStructure(ptr, typeof(FileInfo));
            Marshal.FreeHGlobal(ptr);
        }
    }
}
