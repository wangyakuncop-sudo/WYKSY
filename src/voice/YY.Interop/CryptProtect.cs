using System.Runtime.InteropServices;
using System.Text;

namespace YY.Interop;

/// <summary>
/// Windows DPAPI 封装（<c>CryptProtectData</c> / <c>CryptUnprotectData</c>）。
///
/// ── 为什么用 DPAPI ─────────────────────────────────────
/// 密钥必须落盘（用户不能每次启动重填 6 个 Key），但又不能明文存。
/// DPAPI 把加密密钥交给 Windows 的凭据子系统管理：密文只能在**同一个 Windows 账号
/// 的同一台机器**上解开，把 <c>secrets.bin</c> 拷到别的机器就只是一堆随机字节。
///
/// 对比其它方案：
/// · 自写 AES + 硬编码密码 —— 密码就在 exe 里，等于没加密；
/// · 系统凭据管理器（CredWrite）—— 需要每个 Key 一个条目，且用户能在凭据面板
///   直接读明文，对第三方 Key 反而不合适；
/// · DPAPI —— 零配置、不弹窗、不需要额外密码，是桌面单机应用的正确选择。
///
/// ── 关键细节 ─────────────────────────────────────────
/// · 默认用 <c>CurrentUser</c> 作用域：不需要管理员权限，且只有当前用户能解；
/// · 必须传 entropy（附加熵）：只用 DPAPI 时，同机同用户的任何进程都能解密，
///   加一段固定 entropy 后，别的程序就算拿到文件也不知道该用什么熵去解；
/// · 熵**不是**密码，它同样在 exe 里 —— 它的价值是「防止被随意解密」，
///   不是「对抗有逆向能力的人」。真要对抗逆向，必须让用户设主密码，那是另一种产品。
/// </summary>
public static class CryptProtect
{
    /// <summary>
    /// 附加熵（application entropy）。改动它会导致已有 secrets.bin 全部解不开，
    /// 所以一旦发布就不要再改。
    /// YY 用自己的熵：与同机其它应用（含旧版语音模块）的密文互解不开。
    /// </summary>
    private static readonly byte[] Entropy =
        Encoding.UTF8.GetBytes("YY.SecretBag.v1.7f3a9c2e");

    private const int CryptProtectUiForbidden = 0x1;

    /// <summary>加密。失败抛异常（宁可启动时报错，也不要静默写明文）。</summary>
    public static byte[] Protect(string plain)
    {
        if (plain.Length == 0)
        {
            return Array.Empty<byte>();
        }

        var data = Encoding.UTF8.GetBytes(plain);

        var inBlob = new DataBlob();
        var outBlob = new DataBlob();
        var entropyBlob = new DataBlob();

        try
        {
            inBlob.Alloc(data);
            entropyBlob.Alloc(Entropy);

            var ok = CryptProtectData(
                ref inBlob, null, ref entropyBlob, IntPtr.Zero, IntPtr.Zero,
                CryptProtectUiForbidden, ref outBlob);

            if (!ok)
            {
                throw new InvalidOperationException(
                    "CryptProtectData 失败，错误码 " + Marshal.GetLastWin32Error());
            }

            var result = new byte[outBlob.Size];
            Marshal.Copy(outBlob.Data, result, 0, outBlob.Size);
            return result;
        }
        finally
        {
            inBlob.Free();
            outBlob.Free();
            entropyBlob.Free();
        }
    }

    /// <summary>
    /// 解密。**失败返回 null 而不是抛异常** —— 换机器 / 换用户 / 熵改过都会失败，
    /// 这时正确的行为是「当作没有存过密钥，重新导入种子」，而不是让应用起不来。
    /// </summary>
    public static string? Unprotect(byte[] cipher)
    {
        if (cipher.Length == 0)
        {
            return string.Empty;
        }

        var inBlob = new DataBlob();
        var outBlob = new DataBlob();
        var entropyBlob = new DataBlob();

        try
        {
            inBlob.Alloc(cipher);
            entropyBlob.Alloc(Entropy);

            var ok = CryptUnprotectData(
                ref inBlob, IntPtr.Zero, ref entropyBlob, IntPtr.Zero, IntPtr.Zero,
                CryptProtectUiForbidden, ref outBlob);

            if (!ok)
            {
                return null;
            }

            var bytes = new byte[outBlob.Size];
            Marshal.Copy(outBlob.Data, bytes, 0, outBlob.Size);
            return Encoding.UTF8.GetString(bytes);
        }
        finally
        {
            inBlob.Free();
            outBlob.Free();
            entropyBlob.Free();
        }
    }

    // ── P/Invoke ──

    [StructLayout(LayoutKind.Sequential)]
    private struct DataBlob
    {
        public int Size;
        public IntPtr Data;

        public void Alloc(byte[] bytes)
        {
            Size = bytes.Length;
            Data = Marshal.AllocHGlobal(bytes.Length);
            Marshal.Copy(bytes, 0, Data, bytes.Length);
        }

        /// <summary>必须用 LocalFree 释放 —— 这是 CryptProtect 分配的，不能用 FreeHGlobal。</summary>
        public void Free()
        {
            if (Data != IntPtr.Zero)
            {
                LocalFree(Data);
                Data = IntPtr.Zero;
                Size = 0;
            }
        }
    }

    [DllImport("crypt32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CryptProtectData(
        ref DataBlob pDataIn,
        string? szDataDescr,
        ref DataBlob pOptionalEntropy,
        IntPtr pvReserved,
        IntPtr pPromptStruct,
        int dwFlags,
        ref DataBlob pDataOut);

    [DllImport("crypt32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CryptUnprotectData(
        ref DataBlob pDataIn,
        IntPtr ppszDataDescr,
        ref DataBlob pOptionalEntropy,
        IntPtr pvReserved,
        IntPtr pPromptStruct,
        int dwFlags,
        ref DataBlob pDataOut);

    [DllImport("kernel32.dll")]
    private static extern IntPtr LocalFree(IntPtr hMem);
}