// 网络前向：18x5x5 -> policy[18] + value[-1,1]
// 权重以 base64 内嵌（weights.h），启动时解码一次。
// BatchNorm 已在导出阶段折进卷积，这里只有 conv + ReLU + linear。
#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <immintrin.h>   // SSE2 是 x86-64 基线；AVX2 靠运行时检测后才有条件调用

#include "weights.h"
#include "weights2.h"

namespace net {

const int CIN = 18;
const int C1 = 32;
const int C2 = 64;
const int FC = 128;
const int ACT = 18;

static float g_w[NET_N];
static float g_w2[NET_N];
static bool g_ready = false;
static bool g_ready2 = false;
static bool g_avx2 = false;      // 运行时探测：CPU 支持 AVX2 就走 8 宽路径

inline int b64v(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

// 返回 false 表示解码失败或校验和不符（此时不要用网络，走保底策略）
inline bool init() {
    if (g_ready) return true;
#if defined(__x86_64__) || defined(__i386__) || defined(_M_X64)
    g_avx2 = __builtin_cpu_supports("avx2");
#endif
    unsigned char* out = reinterpret_cast<unsigned char*>(g_w);
    const size_t len = sizeof(NET_B64) - 1;
    size_t oi = 0;
    uint32_t buf = 0;
    int bits = 0;
    for (size_t i = 0; i < len; ++i) {
        int v = b64v(NET_B64[i]);
        if (v < 0) continue;
        buf = (buf << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (oi < (size_t)NET_N * 4) out[oi++] = (unsigned char)((buf >> bits) & 0xFF);
        }
    }
    if (oi != (size_t)NET_N * 4) return false;
    double sum = 0.0;
    for (int i = 0; i < NET_N; ++i) sum += (double)g_w[i];
    g_ready = true;
    return std::fabs(sum - NET_CHECKSUM) < 1e-2;
}

// 第二套权重（集成用）
inline bool init2() {
    if (g_ready2) return true;
    unsigned char* out = reinterpret_cast<unsigned char*>(g_w2);
    const size_t len = sizeof(NET2_B64) - 1;
    size_t oi = 0;
    uint32_t buf = 0;
    int bits = 0;
    for (size_t i = 0; i < len; ++i) {
        int v = b64v(NET2_B64[i]);
        if (v < 0) continue;
        buf = (buf << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (oi < (size_t)NET2_N * 4) out[oi++] = (unsigned char)((buf >> bits) & 0xFF);
        }
    }
    if (oi != (size_t)NET2_N * 4) return false;
    double sum = 0.0;
    for (int i = 0; i < NET2_N; ++i) sum += (double)g_w2[i];
    g_ready2 = true;
    return std::fabs(sum - NET2_CHECKSUM) < 1e-2;
}

// x: [18][5][5]（行优先），pi: [18]，*pv: 标量
// 一次算 4 个相邻输出位置的 3x3 卷积（输入布局行宽 7，偏移 0..16 对应 9 个邻域）
static inline __m128 conv3x3(const float* p, const float* w) {
    __m128 a = _mm_mul_ps(_mm_set1_ps(w[0]), _mm_loadu_ps(p + 0));
    a = _mm_add_ps(a, _mm_mul_ps(_mm_set1_ps(w[1]), _mm_loadu_ps(p + 1)));
    a = _mm_add_ps(a, _mm_mul_ps(_mm_set1_ps(w[2]), _mm_loadu_ps(p + 2)));
    a = _mm_add_ps(a, _mm_mul_ps(_mm_set1_ps(w[3]), _mm_loadu_ps(p + 8)));
    a = _mm_add_ps(a, _mm_mul_ps(_mm_set1_ps(w[4]), _mm_loadu_ps(p + 9)));
    a = _mm_add_ps(a, _mm_mul_ps(_mm_set1_ps(w[5]), _mm_loadu_ps(p + 10)));
    a = _mm_add_ps(a, _mm_mul_ps(_mm_set1_ps(w[6]), _mm_loadu_ps(p + 16)));
    a = _mm_add_ps(a, _mm_mul_ps(_mm_set1_ps(w[7]), _mm_loadu_ps(p + 17)));
    a = _mm_add_ps(a, _mm_mul_ps(_mm_set1_ps(w[8]), _mm_loadu_ps(p + 18)));
    return a;
}

// ---------------------------------------------------------------- AVX2 路径
// 一次算 8 个相邻输出位置（c=0..7），前 5 个有效。行宽 8，所以不会跨行也不会越界。
// 用 target 属性单独编译，这样整个程序不需要 -mavx2，运行时检测不到就退回 SSE。

__attribute__((target("avx2")))
static inline __m256 conv3x3_avx(const float* p, const float* w) {
    __m256 a = _mm256_mul_ps(_mm256_set1_ps(w[0]), _mm256_loadu_ps(p + 0));
    a = _mm256_add_ps(a, _mm256_mul_ps(_mm256_set1_ps(w[1]), _mm256_loadu_ps(p + 1)));
    a = _mm256_add_ps(a, _mm256_mul_ps(_mm256_set1_ps(w[2]), _mm256_loadu_ps(p + 2)));
    a = _mm256_add_ps(a, _mm256_mul_ps(_mm256_set1_ps(w[3]), _mm256_loadu_ps(p + 8)));
    a = _mm256_add_ps(a, _mm256_mul_ps(_mm256_set1_ps(w[4]), _mm256_loadu_ps(p + 9)));
    a = _mm256_add_ps(a, _mm256_mul_ps(_mm256_set1_ps(w[5]), _mm256_loadu_ps(p + 10)));
    a = _mm256_add_ps(a, _mm256_mul_ps(_mm256_set1_ps(w[6]), _mm256_loadu_ps(p + 16)));
    a = _mm256_add_ps(a, _mm256_mul_ps(_mm256_set1_ps(w[7]), _mm256_loadu_ps(p + 17)));
    a = _mm256_add_ps(a, _mm256_mul_ps(_mm256_set1_ps(w[8]), _mm256_loadu_ps(p + 18)));
    return a;
}

// 把 8 宽结果里的前 5 个有效 lane 写进一行
__attribute__((target("avx2")))
static inline void store5_avx(float* dst, __m256 acc) {
    acc = _mm256_max_ps(acc, _mm256_setzero_ps());
    _mm_storeu_ps(dst, _mm256_castps256_ps128(acc));
    dst[4] = _mm_cvtss_f32(_mm256_extractf128_ps(acc, 1));
}

__attribute__((target("avx2")))
static void forwardW_avx(const float* W, const float* x, float* pi, float* pv) {
    alignas(32) static float pad[CIN][8][8];
    alignas(32) static float h1[C1][8][8];
    alignas(32) static float h2[C2][5][5];
    alignas(32) static float f1[FC];

    const float* W1 = W + W1_OFF;
    const float* B1 = W + B1_OFF;
    const float* W2 = W + W2_OFF;
    const float* B2 = W + B2_OFF;
    const float* WFC = W + WFC_OFF;
    const float* BFC = W + BFC_OFF;

    // 边界清零只需做一次：conv1 每步都会覆盖 [1..5][1..5]，其余格子恒为 0
    static bool cleared = false;
    if (!cleared) {
        float* pp = &pad[0][0][0];
        for (int k = 0; k < CIN * 64; ++k) pp[k] = 0.0f;
        float* ph = &h1[0][0][0];
        for (int k = 0; k < C1 * 64; ++k) ph[k] = 0.0f;
        cleared = true;
    }
    for (int i = 0; i < CIN; ++i)
        for (int r = 0; r < 5; ++r)
            for (int c = 0; c < 5; ++c) pad[i][r + 1][c + 1] = x[i * 25 + r * 5 + c];

    for (int o = 0; o < C1; ++o) {
        const float* w = W1 + o * CIN * 9;
        const __m256 vb = _mm256_set1_ps(B1[o]);
        for (int r = 0; r < 5; ++r) {
            __m256 acc = vb;
            for (int i = 0; i < CIN; ++i)
                acc = _mm256_add_ps(acc, conv3x3_avx(&pad[i][r][0], w + i * 9));
            store5_avx(&h1[o][r + 1][1], acc);
        }
    }

    for (int o = 0; o < C2; ++o) {
        const float* w = W2 + o * C1 * 9;
        const __m256 vb = _mm256_set1_ps(B2[o]);
        for (int r = 0; r < 5; ++r) {
            __m256 acc = vb;
            for (int i = 0; i < C1; ++i)
                acc = _mm256_add_ps(acc, conv3x3_avx(&h1[i][r][0], w + i * 9));
            store5_avx(&h2[o][r][0], acc);
        }
    }

    const float* feat = &h2[0][0][0];
    for (int o = 0; o < FC; ++o) {
        const float* w = WFC + o * 1600;
        __m256 acc = _mm256_setzero_ps();
        for (int k = 0; k < 1600; k += 8)
            acc = _mm256_add_ps(acc, _mm256_mul_ps(_mm256_loadu_ps(w + k), _mm256_loadu_ps(feat + k)));
        __m128 s4 = _mm_add_ps(_mm256_castps256_ps128(acc), _mm256_extractf128_ps(acc, 1));
        alignas(16) float t[4];
        _mm_storeu_ps(t, s4);
        float s = BFC[o] + ((t[0] + t[1]) + (t[2] + t[3]));
        f1[o] = s > 0.0f ? s : 0.0f;
    }

    const float* WPI = W + WPI_OFF;
    const float* BPI = W + BPI_OFF;
    for (int o = 0; o < ACT; ++o) {
        const float* w = WPI + o * FC;
        float acc = BPI[o];
        for (int k = 0; k < FC; ++k) acc += w[k] * f1[k];
        pi[o] = acc;
    }

    const float* WV = W + WV_OFF;
    float acc = W[BV_OFF];
    for (int k = 0; k < FC; ++k) acc += WV[k] * f1[k];
    *pv = std::tanh(acc);
}

inline void forwardW(const float* W, const float* x, float* pi, float* pv) {
    if (g_avx2) { forwardW_avx(W, x, pi, pv); return; }

    // 行宽取 8（而不是 7）：这样 AVX 一次读 8 个 float 不会跨到下一行，
    // 也不会在最后一行越界。只有 [0..6][0..6] 有意义，第 7 列/行是死区。
    alignas(32) static float pad[CIN][8][8];
    alignas(32) static float h1[C1][8][8];      // 也带一圈 0，conv2 就不用判边界
    alignas(16) static float h2[C2][5][5];
    alignas(16) static float f1[FC];

    const float* W1 = W + W1_OFF;
    const float* B1 = W + B1_OFF;
    const float* W2 = W + W2_OFF;
    const float* B2 = W + B2_OFF;
    const float* WFC = W + WFC_OFF;
    const float* BFC = W + BFC_OFF;

    // 先补边，卷积里就不用判边界（5x5 只有 25 个位置，边界检查的开销不能忽略）
    // 边界清零只需做一次：conv1 每步都会覆盖 [1..5][1..5]，其余格子恒为 0
    static bool cleared = false;
    if (!cleared) {
        float* pp = &pad[0][0][0];
        for (int k = 0; k < CIN * 64; ++k) pp[k] = 0.0f;
        float* ph = &h1[0][0][0];
        for (int k = 0; k < C1 * 64; ++k) ph[k] = 0.0f;
        cleared = true;
    }
    for (int i = 0; i < CIN; ++i)
        for (int r = 0; r < 5; ++r)
            for (int c = 0; c < 5; ++c) pad[i][r + 1][c + 1] = x[i * 25 + r * 5 + c];

    // conv1: 18 -> 32（输出写进 h1 的 [1..5][1..5]）
    // SSE：一次算 4 个相邻输出位置（c=0..3），第 5 个位置（c=4）单算。
    // 布局是 [i][r][c]，同一行内 c 连续，4 个输出位置的同一邻域偏移也是连续的 4 个 float，
    // 所以 loadu 一次取出正好对应 4 个输出。
    for (int o = 0; o < C1; ++o) {
        const float* w = W1 + o * CIN * 9;
        const float b = B1[o];
        const __m128 vb = _mm_set1_ps(b);
        const __m128 zero = _mm_setzero_ps();
        for (int r = 0; r < 5; ++r) {
            __m128 acc = vb;                                // c=0..3
            for (int i = 0; i < CIN; ++i)
                acc = _mm_add_ps(acc, conv3x3(&pad[i][r][0], w + i * 9));
            _mm_storeu_ps(&h1[o][r + 1][1], _mm_max_ps(acc, zero));

            __m128 acc4 = vb;                               // c=1..4，只用第 4 个分量
            for (int i = 0; i < CIN; ++i)
                acc4 = _mm_add_ps(acc4, conv3x3(&pad[i][r][1], w + i * 9));
            acc4 = _mm_max_ps(acc4, zero);
            alignas(16) float t4[4];
            _mm_storeu_ps(t4, acc4);
            h1[o][r + 1][5] = t4[3];
        }
    }

    // conv2: 32 -> 64
    // 循环顺序是"权重在外、位置在内"：同一个 (o,i) 的 9 个权重只读一次，
    // 25 个位置共用，避免原来"每个位置重新读一遍 9 个权重"的 25 倍重复加载。
    // conv2: 32 -> 64，同样一次算 4 个相邻位置（c=0..3），第 5 个单算
    for (int o = 0; o < C2; ++o) {
        const float* w = W2 + o * C1 * 9;
        const float b = B2[o];
        const __m128 vb = _mm_set1_ps(b);
        const __m128 zero = _mm_setzero_ps();
        for (int r = 0; r < 5; ++r) {
            __m128 acc = vb;                                // c=0..3
            for (int i = 0; i < C1; ++i)
                acc = _mm_add_ps(acc, conv3x3(&h1[i][r][0], w + i * 9));
            _mm_storeu_ps(&h2[o][r][0], _mm_max_ps(acc, zero));

            __m128 acc4 = vb;                               // c=1..4，只用第 4 个分量
            for (int i = 0; i < C1; ++i)
                acc4 = _mm_add_ps(acc4, conv3x3(&h1[i][r][1], w + i * 9));
            acc4 = _mm_max_ps(acc4, zero);
            alignas(16) float t4[4];
            _mm_storeu_ps(t4, acc4);
            h2[o][r][4] = t4[3];
        }
    }

    // fc: 1600 -> 128，flatten 顺序按 [通道][行][列]（与 PyTorch 一致）
    // 1600 正好是 4 的倍数，可以直接向量化点积
    const float* feat = &h2[0][0][0];
    for (int o = 0; o < FC; ++o) {
        const float* w = WFC + o * 1600;
        __m128 acc = _mm_setzero_ps();
        for (int k = 0; k < 1600; k += 4)
            acc = _mm_add_ps(acc, _mm_mul_ps(_mm_loadu_ps(w + k), _mm_loadu_ps(feat + k)));
        alignas(16) float t[4];
        _mm_storeu_ps(t, acc);
        float s = BFC[o] + ((t[0] + t[1]) + (t[2] + t[3]));
        f1[o] = s > 0.0f ? s : 0.0f;
    }

    const float* WPI = W + WPI_OFF;
    const float* BPI = W + BPI_OFF;
    for (int o = 0; o < ACT; ++o) {
        const float* w = WPI + o * FC;
        float acc = BPI[o];
        for (int k = 0; k < FC; ++k) acc += w[k] * f1[k];
        pi[o] = acc;
    }

    const float* WV = W + WV_OFF;
    float acc = W[BV_OFF];
    for (int k = 0; k < FC; ++k) acc += WV[k] * f1[k];
    *pv = std::tanh(acc);
}

// 单模型前向
inline void forward(const float* x, float* pi, float* pv) {
    forwardW(g_w, x, pi, pv);
}

// 双模型集成：两套权重的 value 取平均（policy 用第一套，剪枝不用它）
inline bool g_use2 = true;      // 仅本地实验：false 表示只用第一套权重

inline void forwardAve(const float* x, float* pi, float* pv) {
    float v2 = 0.0f;
    forwardW(g_w, x, pi, pv);
    if (g_ready2 && g_use2) {
        float pi2[ACT];
        forwardW(g_w2, x, pi2, &v2);
        *pv = 0.5f * (*pv + v2);
    }
}

}  // namespace net
