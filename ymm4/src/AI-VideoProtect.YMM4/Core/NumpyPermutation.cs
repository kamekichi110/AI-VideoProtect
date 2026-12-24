// 出典: windows/FrameProtect.Windows/Core/ からコピー（AI-VideoProtect リポジトリ内）。
// アルゴリズムは Python版 frameprotect_core.py と互換。
namespace FrameProtect.Core;

/// <summary>
/// NumPy <c>default_rng(7).permutation(n)</c> の再現。
///
/// Python版 (frameprotect_core.py) はビット割当に
/// <c>np.random.default_rng(7).permutation(len(pairs))</c> を使うため、
/// Windows版で復号互換を保つには SeedSequence + PCG64 + shuffle の
///  bounded 乱数までビット単位で一致させる必要がある。
/// Web版は事前計算テーブル方式だが、こちらはアルゴリズム自体を移植したので
/// 任意の解像度（任意のスロット数）で Python版と互換になる。
///
/// 構成:
///   1. SeedSequence(7): entropy を4ワードのプールへ hashmix/mix で混ぜる
///   2. generate_state(8): プールから uint32 x8 を生成し uint64 x4 に組む
///   3. PCG64 (XSL-RR 128/64) の標準シーディング
///      (state=0, inc=(initseq&lt;&lt;1)|1, step, state+=initstate, step)
///   4. next64 は「先に step してから新 state で出力」(NumPy の pcg64_next)
///   5. next32 は next64 の下位32bitを先に返し、上位32bitをバッファする
///   6. shuffle の bounded は mask 方式の棄却サンプリング (32bit)
///
/// 検証: Python (numpy 1.26.4) に対して
///   pool / generate_state / random_raw / permutation(n)
///   (n = 2,3,4,5,17,100,999,2304,4608,10368,18432,50000)
/// の全一致を確認済み。アプリの --selftest でも代表値を照合する。
/// </summary>
public static class NumpyPermutation
{
    private const uint InitA = 0x43b0d7e5;
    private const uint MultA = 0x931e8875;
    private const uint InitB = 0x8b51f9dd;
    private const uint MultB = 0x58f38ded;
    private const uint MixMultL = 0xca01f9dd;
    private const uint MixMultR = 0x4973f715;
    private const int XShift = 16;
    private const int PoolSize = 4;

    // PCG64 multiplier: 0x2360ed051fc65da44385df649fccf645
    private static readonly UInt128 PcgMult =
        ((UInt128)2549297995355413924UL << 64) | 4865540595714422341UL;

    /// <summary>default_rng(seed).permutation(n) と同じ並びを返す。</summary>
    public static int[] Permutation(int n, uint seed = 7)
    {
        var rng = new Pcg64(seed);
        var a = new int[n];
        for (int i = 0; i < n; i++) a[i] = i;
        // Fisher-Yates (NumPy Generator.shuffle と同じ向き)
        for (int i = n - 1; i > 0; i--)
        {
            int j = (int)rng.Bounded32((uint)(i + 1));
            (a[i], a[j]) = (a[j], a[i]);
        }
        return a;
    }

    private static uint HashMix(uint value, ref uint hashConst)
    {
        unchecked
        {
            uint v = value ^ hashConst;
            hashConst *= MultA;
            v *= hashConst;
            v ^= v >> XShift;
            return v;
        }
    }

    private static uint Mix(uint x, uint y)
    {
        unchecked
        {
            uint r = MixMultL * x - MixMultR * y;
            r ^= r >> XShift;
            return r;
        }
    }

    /// <summary>SeedSequence(seed).pool（seed は uint32 1ワード前提）。</summary>
    internal static uint[] SeedPool(uint seed)
    {
        uint hc = InitA;
        var pool = new uint[PoolSize];
        for (int i = 0; i < PoolSize; i++)
            pool[i] = HashMix(i == 0 ? seed : 0u, ref hc);
        for (int src = 0; src < PoolSize; src++)
            for (int dst = 0; dst < PoolSize; dst++)
                if (src != dst)
                    pool[dst] = Mix(pool[dst], HashMix(pool[src], ref hc));
        return pool;
    }

    /// <summary>SeedSequence.generate_state(nWords)（uint32）。</summary>
    internal static uint[] GenerateState(uint[] pool, int nWords)
    {
        var outWords = new uint[nWords];
        uint hc = InitB;
        for (int i = 0; i < nWords; i++)
        {
            unchecked
            {
                uint v = pool[i % PoolSize] ^ hc;
                hc *= MultB;
                v *= hc;
                v ^= v >> XShift;
                outWords[i] = v;
            }
        }
        return outWords;
    }

    internal sealed class Pcg64
    {
        private UInt128 _state;
        private readonly UInt128 _inc;
        private bool _hasUInt32;
        private uint _uinteger;

        public Pcg64(uint seed)
        {
            uint[] w32 = GenerateState(SeedPool(seed), 8);
            var w = new ulong[4];
            for (int i = 0; i < 4; i++)
                w[i] = w32[2 * i] | ((ulong)w32[2 * i + 1] << 32);
            // NumPy PCG64 の initstate / initseq の組み立て
            UInt128 initState = ((UInt128)w[0] << 64) | w[1];
            UInt128 initSeq = ((UInt128)w[2] << 64) | w[3];
            unchecked
            {
                _inc = (initSeq << 1) | 1;
                _state = 0;
                Step();
                _state += initState;
                Step();
            }
        }

        private void Step()
        {
            unchecked { _state = _state * PcgMult + _inc; }
        }

        public ulong Next64()
        {
            Step(); // NumPy は先に進めてから新 state で出力する
            ulong x = (ulong)(_state >> 64) ^ (ulong)_state;
            int rot = (int)(_state >> 122);
            return (x >> rot) | (x << ((-rot) & 63));
        }

        public uint Next32()
        {
            if (_hasUInt32)
            {
                _hasUInt32 = false;
                return _uinteger;
            }
            ulong x = Next64();
            _hasUInt32 = true;
            _uinteger = (uint)(x >> 32); // 上位を次回用に保持
            return (uint)x;              // 下位を先に返す
        }

        /// <summary>NumPy shuffle 用 bounded（mask 棄却、bound &gt;= 1）。</summary>
        public uint Bounded32(uint bound)
        {
            uint mask = bound - 1;
            mask |= mask >> 1;
            mask |= mask >> 2;
            mask |= mask >> 4;
            mask |= mask >> 8;
            mask |= mask >> 16;
            while (true)
            {
                uint v = Next32() & mask;
                if (v < bound) return v;
            }
        }
    }
}
