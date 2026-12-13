// EinStein würfelt nicht! —— Botzone 提交版
//
// 单文件、无第三方依赖（除标准库）：JSON 解析 + 网络前向 + depth2 expectimax + 协议。
//
// 协议要点（对照 judger.cpp）：
//   * 布局阶段：裁判同时给双方发请求（content 里同时有 "0" 和 "1"），回 {"code":637}
//   * 走子阶段：content 里只有一个 key，就是本次要我方走的；回 {"x0","y0","x1","y1"}
//   * 请求里自带 board，不需要自己重放 log（更不容易错）
//
// 保底：任何解析/推理失败都退回"按贪心规则选一个合法着法"，绝不输出非法着法。
#include <chrono>
#include <cmath>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "net.h"

// ---------------------------------------------------------------- JSON
struct JVal {
    enum { NUL = 0, NUM, STR, BOOL, ARR, OBJ } type = NUL;
    double num = 0;
    bool b = false;
    std::string s;
    std::vector<JVal> a;
    std::vector<std::pair<std::string, JVal> > o;

    const JVal* get(const char* k) const {
        if (type != OBJ) return nullptr;
        for (size_t i = 0; i < o.size(); ++i)
            if (o[i].first == k) return &o[i].second;
        return nullptr;
    }
    int asInt() const { return type == NUM ? (int)(num + (num >= 0 ? 0.5 : -0.5)) : 0; }
};

static const char* g_base = nullptr;
static size_t g_err = 0;
static inline void markErr(const char* p) { if (g_base) g_err = (size_t)(p - g_base); }

struct JParser {
    const char* p;
    const char* e;

    void ws() {
        while (p < e && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) ++p;
    }
    bool lit(const char* t) {
        size_t n = strlen(t);
        if ((size_t)(e - p) < n || strncmp(p, t, n) != 0) return false;
        p += n;
        return true;
    }
    bool str(std::string& out) {
        if (p >= e || *p != '"') { markErr(p); return false; }
        ++p;
        out.clear();
        while (p < e) {
            char c = *p++;
            if (c == '"') return true;
            if (c != '\\') { out.push_back(c); continue; }
            if (p >= e) { markErr(p); return false; }
            char k = *p++;
            switch (k) {
                case 'n': out.push_back('\n'); break;
                case 't': out.push_back('\t'); break;
                case 'r': out.push_back('\r'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'u':
                    // 只用于键名/字符串，非 ASCII 直接跳过
                    if (e - p >= 4) p += 4;
                    out.push_back('?');
                    break;
                default: out.push_back(k);
            }
        }
        markErr(p);
        return false;
    }
    bool value(JVal& v) {
        ws();
        if (p >= e) { markErr(p); return false; }
        char c = *p;
        if (c == '{') {
            ++p;
            v.type = JVal::OBJ;
            ws();
            if (p < e && *p == '}') { ++p; return true; }
            while (p < e) {
                std::string k;
                ws();                       // 逗号后面可能有空格（Python 的 json.dumps 默认会加）
                if (!str(k)) return false;
                ws();
                if (p >= e || *p != ':') { markErr(p); return false; }
                ++p;
                JVal child;
                if (!value(child)) return false;
                v.o.push_back(std::make_pair(k, child));
                ws();
                if (p < e && *p == ',') { ++p; continue; }
                if (p < e && *p == '}') { ++p; return true; }
                markErr(p);
                return false;
            }
            markErr(p);
            return false;
        }
        if (c == '[') {
            ++p;
            v.type = JVal::ARR;
            ws();
            if (p < e && *p == ']') { ++p; return true; }
            while (p < e) {
                JVal child;
                if (!value(child)) return false;
                v.a.push_back(child);
                ws();
                if (p < e && *p == ',') { ++p; continue; }
                if (p < e && *p == ']') { ++p; return true; }
                markErr(p);
                return false;
            }
            markErr(p);
            return false;
        }
        if (c == '"') {
            v.type = JVal::STR;
            return str(v.s);
        }
        if (lit("true")) { v.type = JVal::BOOL; v.b = true; return true; }
        if (lit("false")) { v.type = JVal::BOOL; v.b = false; return true; }
        if (lit("null")) { v.type = JVal::NUL; return true; }
        char* endp = nullptr;
        double d = strtod(p, &endp);
        if (endp == p) { markErr(p); return false; }
        p = endp;
        v.type = JVal::NUM;
        v.num = d;
        return true;
    }
};

static bool parseJSON(const std::string& text, JVal& root) {
    JParser ps;
    ps.p = text.c_str();
    ps.e = text.c_str() + text.size();
    g_base = text.c_str();
    g_err = text.size();
    if (!ps.value(root)) return false;
    return true;
}

// ---------------------------------------------------------------- 局面
static const int CAP = 25;
static int MY_LAYOUT_CODE = 637;   // EWN_LAYOUT 可覆盖（仅本地实验）   // = perm [6,2,4,3?..] 见 ewn_layout_probe；我们训练的布局

struct St {
    int my[7];      // 1..6 号棋位置，25 = 已阵亡；坐标是"当前行棋方视角"
    int op[7];
};

static inline int mir(int c) { return c >= CAP ? CAP : (24 - c); }

static inline bool canDrift(int c, int drift) {
    int col = c % 5;
    if (drift == 1) return col != 4;
    if (drift == 5) return c <= 19;
    if (drift == 6) return c <= 18 && col != 4;
    return false;
}

static St flip(const St& s) {
    St t;
    for (int i = 1; i <= 6; ++i) {
        t.my[i] = mir(s.op[i]);
        t.op[i] = mir(s.my[i]);
    }
    return t;
}

// 掷出 dice 时能动哪些编号；返回个数，写进 out
static int movableNums(const St& s, int dice, int out[2]) {
    if (s.my[dice] < CAP) { out[0] = dice; return 1; }
    int n = 0;
    for (int k = dice - 1; k >= 1; --k)
        if (s.my[k] < CAP) { out[n++] = k; break; }
    for (int k = dice + 1; k <= 6; ++k)
        if (s.my[k] < CAP) { out[n++] = k; break; }
    return n;
}

// 着法：(piece, drift)，drift ∈ {1,5,6}
static int legalMoves(const St& s, int dice, int pOut[6], int dOut[6]) {
    int nums[2];
    int nn = movableNums(s, dice, nums);
    int n = 0;
    const int dr[3] = {1, 5, 6};
    for (int i = 0; i < nn; ++i) {
        int piece = nums[i];
        int from = s.my[piece];
        for (int j = 0; j < 3; ++j)
            if (canDrift(from, dr[j])) {
                pOut[n] = piece;
                dOut[n] = dr[j];
                ++n;
            }
    }
    return n;
}

// 走一步；win 表示走完立刻获胜。返回 false 表示非法。
static bool applyMove(const St& s, int piece, int drift, St& out, bool& win) {
    int from = s.my[piece];
    if (from >= CAP || !canDrift(from, drift)) return false;
    int to = from + drift;
    out = s;
    for (int i = 1; i <= 6; ++i) {          // 目标格上的己方/对方棋都被吃
        if (i != piece && out.my[i] == to) out.my[i] = CAP;
        if (out.op[i] == to) out.op[i] = CAP;
    }
    out.my[piece] = to;
    win = (to == 24);
    if (!win) {
        bool any = false;
        for (int i = 1; i <= 6; ++i)
            if (out.op[i] < CAP) { any = true; break; }
        win = !any;
    }
    return true;
}

// ---------------------------------------------------------------- 网络评估
static float g_x[18 * 25];

// ---- 时间预算 ----
// 平台每回合 1 秒（首回合翻倍），但我们不知道它测的是进程总时长还是别的，
// 所以给搜索留一个硬上限：到点就停手，用已经算出来的最好着法。
static inline double nowMs() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}
static double g_deadline = 0.0;
static const double SEARCH_BUDGET_MS = 750.0;   // 搜索最多花这么久（平台限 1000ms/回合）
static inline bool timeUp() { return g_deadline > 0.0 && nowMs() > g_deadline; }

static inline void buildBase(const St& s) {
    for (int i = 0; i < 18 * 25; ++i) g_x[i] = 0.0f;
    for (int i = 1; i <= 6; ++i) {
        int c = s.my[i];
        if (c < CAP) g_x[(i - 1) * 25 + c] = 1.0f;
    }
    for (int i = 1; i <= 6; ++i) {
        int c = s.op[i];
        if (c < CAP) g_x[(6 + i - 1) * 25 + c] = 1.0f;
    }
}

// ---------------------------------------------------------------- 手写启发式评估
// 用途：造一个"手写评估 + 深搜"的对手，模拟天梯上第一名 / titanium 那一类 bot。
// 他们就是靠这套打法压我们的（903ms、内存 209KB、无网络权重）。
// 开启方式：环境变量 EWN_HAND=1。不开时走原来的网络评估，行为完全不变。
static bool g_hand = false;

// ---------------- 手写评估用到的三个基础量（全部是 O(6) 或 O(18)，叶子可承受） ----------------

// 这个位置能否一步走到 24（对方坐标同样适用：镜像后目标也是 24）
static inline bool stepToWin(int c) {
    if (c >= CAP) return false;
    int need = 24 - c;
    if (need == 1) return (c % 5) != 4;
    if (need == 5) return c <= 19;
    if (need == 6) return c <= 18 && (c % 5) != 4;
    return false;
}

// 编号自由度：6 个骰子面里，有几次"两枚棋子都能动"（Polaris 提的观察，实测独立相关 +0.214）
static float flexOf(const int pos[7]) {
    int c = 0;
    for (int d = 1; d <= 6; ++d) {
        if (pos[d] < CAP) continue;                  // d 号还活着 -> 只有一种选择
        bool below = false, above = false;
        for (int k = d - 1; k >= 1; --k) if (pos[k] < CAP) { below = true; break; }
        for (int k = d + 1; k <= 6; ++k) if (pos[k] < CAP) { above = true; break; }
        if (below && above) ++c;
    }
    return (float)c / 6.0f;
}

// src 方有多少枚棋子正被 dst 方"可以直接踩到"（不管骰子，纯几何威胁；
// 这是 titanium 那种 capture-aware 评估的最小版本）
static int threatCount(const int src[7], const int dst[7]) {
    int n = 0;
    for (int i = 1; i <= 6; ++i) {
        int c = src[i];
        if (c >= CAP) continue;
        bool hit = false;
        for (int j = 1; j <= 6 && !hit; ++j) {
            int p = dst[j];
            if (p >= CAP) continue;
            if (p + 1 == c || p + 5 == c || p + 6 == c) hit = true;
        }
        if (hit) ++n;
    }
    return n;
}

// ---- 基准阶梯（借鉴天梯第一名的做法）----
// 他有 4 个版本 0 的冻结基准 bot，能力逐级递增，用来量"每一项改动值多少"。
// 这里用同一套代码复刻，级别编码进 selfplay 的深度参数：level*100 + depth。
//   L1 = 完整手写评估（我们原来的假想敌）
//   L2 = 切比雪夫距离贪心
//   L3 = 静态棋盘价值表
//   L4 = 攻守评分（有子力/威胁，但没有编号自由度）
static int g_handLevel = 1;

static inline int chebGoal(int c) {
    int r = c / 5, q = c % 5;
    int dr = 4 - r, dq = 4 - q;
    return dr > dq ? dr : dq;
}

// 静态棋盘价值表：越靠近终点越值钱，中心略加成（经典 PST 的味道）
static inline float pstValue(int c) {
    int r = c / 5, q = c % 5;
    float adv = (float)(4 - chebGoal(c)) * 1.6f;
    int dctr = (r > 2 ? r - 2 : 2 - r) + (q > 2 ? q - 2 : 2 - q);
    float ctr = (float)(4 - dctr) * 0.25f;
    return adv + ctr;
}

// 手写启发式评估
// 权重取的是离线回归得到的独立贡献排序（推进度 +0.465 > 编号自由度 +0.214 > 子力 > 威胁），
// 再按量纲换算。一步制胜/一步被杀单独给大分——地平线效应最容易被这两件事坑，
// 而深搜正好能把它们从视野外拉回来。
static float handEvalEx(const St& s, bool withFlex) {
    float sc = 0.0f;
    int myn = 0, opn = 0;
    float myAdv = 0.0f, opAdv = 0.0f;
    int myWin = 0, opWin = 0;

    for (int i = 1; i <= 6; ++i) {
        if (s.my[i] < CAP) { ++myn; myAdv += (float)s.my[i]; if (stepToWin(s.my[i])) ++myWin; }
        if (s.op[i] < CAP) { ++opn; opAdv += (float)s.op[i]; if (stepToWin(s.op[i])) ++opWin; }
    }

    // 1) 推进度：平均位置差（归一化到 [-1,1] 量级）
    if (myn && opn) sc += (myAdv / myn - opAdv / opn) / 24.0f * 2.2f;

    // 2) 子力差
    sc += (float)(myn - opn) * 0.18f;

    // 3) 编号自由度
    if (withFlex) sc += (flexOf(s.my) - flexOf(s.op)) * 0.35f;

    // 4) 一步制胜 / 一步被将死（比任何位置特征都重要）
    if (myWin) sc += 0.9f + 0.15f * (float)(myWin - 1);
    if (opWin) sc -= 0.9f + 0.15f * (float)(opWin - 1);

    // 5) 互相威胁的净差
    sc += (float)(threatCount(s.op, s.my) - threatCount(s.my, s.op)) * 0.07f;

    return 0.5f + 0.5f * std::tanh(sc);
}

[[maybe_unused]] static float handEval(const St& s) { return handEvalEx(s, true); }

// 按基准级别分发（g_handLevel）
static float handEvalFor(const St& s) {
    if (g_handLevel == 2) {                 // 切比雪夫距离贪心
        float d = 0.0f;
        for (int i = 1; i <= 6; ++i) {
            if (s.my[i] < CAP) d -= (float)chebGoal(s.my[i]);
            if (s.op[i] < CAP) d += (float)chebGoal(s.op[i]);
        }
        return 0.5f + 0.04f * d;
    }
    if (g_handLevel == 3) {                 // 静态棋盘价值表
        float d = 0.0f;
        for (int i = 1; i <= 6; ++i) {
            if (s.my[i] < CAP) d += pstValue(s.my[i]);
            if (s.op[i] < CAP) d -= pstValue(s.op[i]);
        }
        return 0.5f + 0.05f * d;
    }
    if (g_handLevel == 4) return handEvalEx(s, false);   // 攻守评分（无编号自由度）
    return handEvalEx(s, true);                          // L1：完整手写评估
}

// 一个局面的期望胜率（对 6 个骰子面取平均），返回 [0,1]，是**行棋方**视角
static float g_blend = 1.0f;   // 叶值里网络的权重：1=纯网络（现状），0=纯手写

static float leafValue(const St& s) {
    if (g_hand) return handEvalFor(s);
    buildBase(s);
    float pi[18], v;
    float sum = 0.0f;
    for (int d = 0; d < 6; ++d) {
        for (int k = 0; k < 25; ++k) g_x[(12 + d) * 25 + k] = 1.0f;
        net::forwardAve(g_x, pi, &v);           // 双模型集成：value 取平均
        for (int k = 0; k < 25; ++k) g_x[(12 + d) * 25 + k] = 0.0f;   // 必须清零，否则下一面会同时亮两个骰子通道
        sum += (v + 1.0f) * 0.5f;
    }
    const float vNet = sum / 6.0f;
    if (g_blend < 0.999f) {
        // 混合评估：网络给"全局胜率"，手写项给"具体威胁"（一步胜负/子力/吃子威胁）。
        // 假设：网络的判断平滑但对"对方两步就赢"这类具体威胁不敏感，深搜因此没有抓手。
        const float vHand = handEvalEx(s, true);
        return g_blend * vNet + (1.0f - g_blend) * vHand;
    }
    return vNet;
}

// depth 层搜索，返回 s 行棋方的期望胜率
// 骰子去重（精确等价，不是近似）
// 掷 4 而 4 号已死时顺延到最近的在世棋，可能出现"掷 4 和掷 5 导出的合法着法集合完全相同"。
// 这种情况两棵子树一模一样，只需算一次，再按骰子面数加权——期望值完全不变。
// 这和作者源码里 plus[] 倍率是同一个思想。
static bool sameActions(int n1, const int p1[6], const int d1[6],
                        int n2, const int p2[6], const int d2[6]) {
    if (n1 != n2) return false;
    for (int i = 0; i < n1; ++i)
        if (p1[i] != p2[i] || d1[i] != d2[i]) return false;
    return true;
}

static int g_nodes = 0;          // 调试用：本步搜索展开的节点数
static double g_rootDone = 0, g_rootN = 0;   // 根节点实际评估的候选数 / 候选总数
static double g_deepAdopt = 0, g_deepTry = 0;  // 加深层被采纳的次数 / 尝试次数
static int g_aborted = 0;        // 本次 searchValue 是否因超时被截断（此值不可信）
static int g_prune = 0;          // >0：每个骰子面只搜 policy 打分最高的前 K 个着法

// 用 policy 给某个骰子面下的着法排序，只保留前 k 个（原地改写 pcs/drs）
// 注意：policy 的输入带骰子通道，所以不同骰子面给出的排序不同 ——
// 这就是为什么 prune 模式下必须放弃骰子去重，否则合并后的组没有唯一的排序依据。
static int topKByPolicy(const St& s, int dice, int pcs[6], int drs[6], int n, int k) {
    buildBase(s);
    float pi[18], v;
    for (int q = 0; q < 25; ++q) g_x[(12 + dice - 1) * 25 + q] = 1.0f;
    net::forwardAve(g_x, pi, &v);
    for (int q = 0; q < 25; ++q) g_x[(12 + dice - 1) * 25 + q] = 0.0f;

    int di[6];
    float sc[6];
    for (int i = 0; i < n; ++i) {
        int dd = (drs[i] == 1) ? 0 : ((drs[i] == 5) ? 1 : 2);
        di[i] = i;
        sc[i] = pi[(pcs[i] - 1) * 3 + dd];
    }
    for (int i = 1; i < n; ++i) {              // 插入排序，n <= 6
        int t = di[i];
        float ts = sc[i];
        int j = i - 1;
        while (j >= 0 && sc[j] < ts) { di[j + 1] = di[j]; sc[j + 1] = sc[j]; --j; }
        di[j + 1] = t;
        sc[j + 1] = ts;
    }
    int np[6], nd[6];
    for (int i = 0; i < k; ++i) { np[i] = pcs[di[i]]; nd[i] = drs[di[i]]; }
    for (int i = 0; i < k; ++i) { pcs[i] = np[i]; drs[i] = nd[i]; }
    return k;
}

static float searchValue(const St& s, int depth) {
    if (depth <= 0) return leafValue(s);
    if (timeUp()) { g_aborted = 1; return 0.5f; }   // 时间到：给中性值，并标记"这次没算完"
    ++g_nodes;

    // ---- prune 模式：每面独立、用 policy 取前 K，不走骰子去重 ----
    if (g_prune > 0) {
        float total = 0.0f;
        int cnt = 0;
        for (int dice = 1; dice <= 6; ++dice) {
            int pcs[6], drs[6];
            int n = legalMoves(s, dice, pcs, drs);
            if (n == 0) continue;
            if (n > g_prune) n = topKByPolicy(s, dice, pcs, drs, n, g_prune);
            float best = -1.0f;
            for (int i = 0; i < n; ++i) {
                St child;
                bool win = false;
                if (!applyMove(s, pcs[i], drs[i], child, win)) continue;
                float v;
                if (win) v = 1.0f;
                else {
                    St flipped = flip(child);
                    v = 1.0f - searchValue(flipped, depth - 1);
                }
                if (v > best) best = v;
            }
            if (best >= 0.0f) { total += best; ++cnt; }
        }
        return cnt ? total / cnt : 0.5f;
    }

    int gp[6][6], gd[6][6], gw[6], gn[6];
    int ng = 0;
    for (int dice = 1; dice <= 6; ++dice) {
        int pcs[6], drs[6];
        int n = legalMoves(s, dice, pcs, drs);
        if (n == 0) continue;
        int hit = -1;
        for (int g = 0; g < ng; ++g)
            if (sameActions(gn[g], gp[g], gd[g], n, pcs, drs)) { hit = g; break; }
        if (hit >= 0) {
            ++gw[hit];
        } else {
            gn[ng] = n;
            for (int i = 0; i < n; ++i) { gp[ng][i] = pcs[i]; gd[ng][i] = drs[i]; }
            gw[ng] = 1;
            ++ng;
        }
    }
    if (ng == 0) return 0.5f;

    float total = 0.0f;
    int used = 0;
    for (int g = 0; g < ng; ++g) {
        if (timeUp()) break;
        float best = -1.0f;
        for (int i = 0; i < gn[g]; ++i) {
            St child;
            bool win = false;
            if (!applyMove(s, gp[g][i], gd[g][i], child, win)) continue;
            float v;
            if (win) v = 1.0f;
            else {
                St flipped = flip(child);
                v = 1.0f - searchValue(flipped, depth - 1);
            }
            if (v > best) best = v;
        }
        total += best * gw[g];
        used += gw[g];
    }
    return used ? total / used : 0.5f;
}

// 在给定骰子下选一个着法；返回下标。
// partK > 0 时启用"选择性加深"：先用 depth 排序，再只对前 partK 手多展开一层。
// 超时安全：加深只改进结果，任何一步没算完就退回纯 depth 的结果，最坏等于不加深。
static int chooseMove(const St& s, int pcs[6], int drs[6], int n, int depth, int partK = 0) {
    float v1[8];
    float bestV = -2.0f;
    int bestI = 0;
    int evaluated = 0;
    for (int i = 0; i < n; ++i) {
        if (i > 0 && timeUp()) break;        // 已有一个候选算完，超时就带着它走
        St child;
        bool win = false;
        v1[i] = -2.0f;
        if (!applyMove(s, pcs[i], drs[i], child, win)) continue;
        float v;
        if (win) v = 1.0f;
        else {
            St flipped = flip(child);
            int d = depth;
            if (partK == -2) {
                // 战术延伸：吃子后的局面是"战术未完成"的，浅层评估会系统性误判
                //（吃到手的子会不会马上被吃回）。只给这类分支多展开一层，
                // 安静局面仍用浅评估——网络对安静局面已经看得够准，多搜只会累积误差。
                int to = s.my[pcs[i]] + drs[i];
                bool cap = false;
                for (int j = 1; j <= 6; ++j)
                    if (s.op[j] == to) { cap = true; break; }
                if (cap) d = depth + 1;
            }
            v = 1.0f - searchValue(flipped, d - 1);
        }
        v1[i] = v;
        ++evaluated;
        if (v > bestV) { bestV = v; bestI = i; }
    }
    g_rootDone += evaluated; g_rootN += n;
    if (getenv("EWN_SHOWMOVE")) {          // 调试：列出每个候选着法与它的分数
        fprintf(stderr, "[moves] depth=%d prune=%d n=%d done=%d\n",
                depth, g_prune, n, evaluated);
        for (int i = 0; i < n; ++i)
            fprintf(stderr, "   #%d piece=%d %d->%d  v=%.4f%s\n", i, pcs[i],
                    s.my[pcs[i]], s.my[pcs[i]] + drs[i], v1[i],
                    i == bestI ? "   <== 选中" : "");
    }
    if (bestV >= 1.0f - 1e-6f) return bestI;     // 能直接赢，不用再挑
    if (partK == 0 || n < 2) return bestI;
    if (partK == -2) return bestI;               // 战术延伸已在第一轮做完

    // ---- 迭代加深（partK == -1）：整层加、整层作废 ----
    // 混合深度是致命的：depth3 的值和 depth2 的值不在同一把尺子上，不能直接比大小。
    // 所以这里只有两种状态：这一层所有着法都完整算完（采纳），或中途超时（整层丢弃）。
    if (partK == -1) {
        int cur = depth;
        for (int extra = 1; extra <= 1; ++extra) {
            // 不预设"够不够"：直接尝试，跑不完就整层丢弃（结果仍是上一层）。
            // 反正预算空着也是浪费，失败的代价只是这一步慢，不影响决策质量。
            if (g_deadline > 0.0 && timeUp()) break;
            int nd = cur + 1;
            float v2[8];
            bool complete = true;
            for (int i = 0; i < n && complete; ++i) {
                if (timeUp()) { complete = false; break; }
                St child;
                bool win = false;
                if (!applyMove(s, pcs[i], drs[i], child, win)) { v2[i] = -2.0f; continue; }
                if (win) { v2[i] = 1.0f; continue; }
                St f = flip(child);
                g_aborted = 0;
                float v = 1.0f - searchValue(f, nd - 1);
                if (g_aborted) { complete = false; break; }
                v2[i] = v;
            }
            ++g_deepTry;
            if (!complete) break;                    // 没跑完 —— 整层作废，保留上一层
            ++g_deepAdopt;
            int bi = 0;
            float bv = -2.0f;
            for (int i = 0; i < n; ++i)
                if (v2[i] > bv) { bv = v2[i]; bi = i; }
            bestI = bi;
            cur = nd;
        }
        return bestI;
    }

    // ---- 只加深前 K 手（实测无收益，保留作对照） ----
    int K = partK < n ? partK : n;
    int top[8];
    int kn = 0;
    bool used[8] = {false};
    for (int t = 0; t < K; ++t) {
        int bi = -1;
        float bv = -2.0f;
        for (int i = 0; i < n; ++i)
            if (!used[i] && v1[i] > bv) { bv = v1[i]; bi = i; }
        if (bi < 0) break;
        used[bi] = true;
        top[kn++] = bi;
    }
    if (kn < 2) return bestI;

    float v2[8];
    int done = 0;
    for (int t = 0; t < kn; ++t) {
        if (t > 0 && timeUp()) break;
        int i = top[t];
        St child;
        bool win = false;
        if (!applyMove(s, pcs[i], drs[i], child, win)) { v2[t] = -2.0f; ++done; continue; }
        if (win) { v2[t] = 1.0f; ++done; continue; }
        St flipped = flip(child);
        g_aborted = 0;
        float v = 1.0f - searchValue(flipped, depth);    // depth -> depth+1 层
        if (g_aborted) break;                            // 这个值不完整，丢弃，退回 depth 结果
        v2[t] = v;
        ++done;
    }
    if (done < 2) return bestI;

    int bi = 0;
    float bv = -2.0f;
    for (int t = 0; t < done; ++t)
        if (v2[t] > bv) { bv = v2[t]; bi = t; }
    return top[bi];
}

#ifndef EWN_GUI_NO_MAIN
// ---------------------------------------------------------------- 进程内自战（仅本地实验）
// 一次启动跑多局：每步都启动进程要解码两套权重，实测 1.0-1.5 秒/次，比搜索本身还贵。
// 这里红蓝用不同的 partK，先后手交替，用来量"选择性加深"值多少胜率。
static unsigned g_rs = 2463534242u;
static inline unsigned nextRand() {
    g_rs ^= g_rs << 13;
    g_rs ^= g_rs >> 17;
    g_rs ^= g_rs << 5;
    return g_rs;
}

static void setupInitial(St& s) {
    static const int L0[7] = {0, 5, 1, 10, 2, 6, 0};    // 1~6 号棋所在格（行棋方视角）
    static const int L1[7] = {0, 19, 23, 14, 22, 18, 24};
    for (int i = 1; i <= 6; ++i) { s.my[i] = L0[i]; s.op[i] = L1[i]; }
}

// depth 编码：d = 深度（0=自适应），d+100 = 手写启发式评估
static int runSelfplay(int games, int kA, int kB, unsigned seed, int budgetMs = 0,
                       int depthA = 2, int depthB = -1, int pruneA = 0, int pruneB = 0) {
    if (depthB < 0) depthB = depthA;
    g_rs = seed ? seed : 1u;
    int winA = 0, winB = 0, undecided = 0, winRed = 0;
    int winAred = 0, winAblue = 0, nAred = 0, nAblue = 0;
    std::vector<float> cost;
    cost.reserve((size_t)games * 40);
    for (int g = 0; g < games; ++g) {
        St s;
        setupInitial(s);
        int sideA = (g % 2 == 0) ? 0 : 1;   // A 这一局执哪一方（先后手交替）
        int kRed = (sideA == 0) ? kA : kB;
        int kBlue = (sideA == 0) ? kB : kA;
        int dForA = depthA % 100, dForB = depthB % 100;
        int lvForA = depthA / 100, lvForB = depthB / 100;
        bool hForA = lvForA >= 1, hForB = lvForB >= 1;
        int dRed  = (sideA == 0) ? dForA : dForB;
        int dBlue = (sideA == 0) ? dForB : dForA;
        bool hRed  = (sideA == 0) ? hForA : hForB;
        bool hBlue = (sideA == 0) ? hForB : hForA;
        int lvRed  = (sideA == 0) ? lvForA : lvForB;
        int lvBlue = (sideA == 0) ? lvForB : lvForA;
        int pRed  = (sideA == 0) ? pruneA : pruneB;
        int pBlue = (sideA == 0) ? pruneB : pruneA;
        int side = 0, winner = -1;
        for (int ply = 0; ply < 200; ++ply) {
            int dice = (int)(nextRand() % 6u) + 1;
            int pcs[6], drs[6];
            int n = legalMoves(s, dice, pcs, drs);
            if (n == 0) break;
            int K = (side == 0) ? kRed : kBlue;
            double t0 = nowMs();
            g_deadline = (budgetMs > 0 && n > 1) ? (t0 + budgetMs) : 0.0;   // 与线上一致：每步独立预算
            // depth <= 0 表示自适应：残局（总子数少、分支小）尝试加深，中局保持 depth2。
            // 残局用 partK=-1（迭代加深）：先完整算完 depth2，再尝试 depth3，超时整层丢弃，
            // 最坏退化成 depth2，绝不会因为截断拿到半截的中性估值。
            int d = (side == 0) ? dRed : dBlue;
            bool hd = (side == 0) ? hRed : hBlue;
            int kk = K;
            if (d <= 0) {
                int nal = 0;
                for (int q = 1; q <= 6; ++q) {
                    if (s.my[q] < CAP) ++nal;
                    if (s.op[q] < CAP) ++nal;
                }
                d = 2;
                kk = (nal <= 6) ? -1 : 0;
            }
            g_hand = hd;
            g_handLevel = (side == 0) ? lvRed : lvBlue;
            g_prune = (side == 0) ? pRed : pBlue;
            int idx = chooseMove(s, pcs, drs, n, d, kk);
            g_hand = false;
            g_handLevel = 1;
            g_prune = 0;
            cost.push_back((float)(nowMs() - t0));
            St child;
            bool win = false;
            if (!applyMove(s, pcs[idx], drs[idx], child, win)) break;
            if (win) { winner = side; break; }
            s = flip(child);
            side = 1 - side;
        }
        if (winner == 0) ++winRed;
        if (sideA == 0) ++nAred; else ++nAblue;
        if (winner == sideA) {
            ++winA;
            if (sideA == 0) ++winAred; else ++winAblue;
        }
        else if (winner >= 0) ++winB;
        else ++undecided;
    }
    std::sort(cost.begin(), cost.end());
    auto pct = [&](double q) -> float {
        if (cost.empty()) return 0.0f;
        return cost[(size_t)(q * (cost.size() - 1))];
    };
    printf("SELFPLAY games=%d kA=%d kB=%d seed=%u  Awin=%d Bwin=%d undecided=%d  steps=%d  "
           "Red=%d(%.0f%%)  A先手 %d/%d(%.0f%%) A后手 %d/%d(%.0f%%)  ms p50=%.0f p90=%.0f p99=%.0f max=%.0f  rootEval=%.0f%% deepen=%.0f%%  nets e%d avx%d\n",
           games, kA, kB, seed, winA, winB, undecided, (int)cost.size(),
           winRed, games > 0 ? 100.0 * winRed / games : 0.0,
           winAred, nAred, nAred > 0 ? 100.0 * winAred / nAred : 0.0,
           winAblue, nAblue, nAblue > 0 ? 100.0 * winAblue / nAblue : 0.0,
           pct(0.50), pct(0.90), pct(0.99), cost.empty() ? 0.0f : cost.back(),
           g_rootN > 0 ? 100.0 * g_rootDone / g_rootN : 0.0,
           g_deepTry > 0 ? 100.0 * g_deepAdopt / g_deepTry : 0.0,
           net::g_ready2 ? 1 : 0, net::g_avx2 ? 1 : 0);
    return 0;
}

#endif
// ---------------------------------------------------------------- 棋盘 <-> 状态
// board[r][c]: >0 红方 1..6，<0 蓝方 1..6，0 空
// 注意：State 里 me 是"行棋方视角"坐标，opp 是镜像坐标，两者不在同一参照系。
static bool boardToState(const int board[25], int color, St& s) {
    for (int i = 1; i <= 6; ++i) { s.my[i] = CAP; s.op[i] = CAP; }
    for (int idx = 0; idx < 25; ++idx) {
        int v = board[idx];
        if (v == 0) continue;
        int num = v > 0 ? v : -v;
        if (num < 1 || num > 6) return false;
        // me 和 op 都在"行棋方视角"这同一个参照系里，所以映射公式必须相同
        int cell = (color == 0) ? idx : (24 - idx);
        bool mine = ((v > 0) == (color == 0));
        if (mine) s.my[num] = cell;
        else      s.op[num] = cell;
    }
    return true;
}


// ---------------------------------------------------------------- 保底：直接按裁判规则找合法着法
// 不走 State 转换，独立性更强：即使状态解析出问题，也能给出一个裁判认可的着法。
static bool boardHas(const int b[25], int color, int num) {
    for (int i = 0; i < 25; ++i) {
        int v = b[i];
        if (v == 0) continue;
        if (((v > 0) == (color == 0)) && (v > 0 ? v : -v) == num) return true;
    }
    return false;
}

static int boardNumbers(const int b[25], int color, int dice, int out[2]) {
    if (boardHas(b, color, dice)) { out[0] = dice; return 1; }
    int n = 0;
    for (int k = dice - 1; k >= 1; --k)
        if (boardHas(b, color, k)) { out[n++] = k; break; }
    for (int k = dice + 1; k <= 6; ++k)
        if (boardHas(b, color, k)) { out[n++] = k; break; }
    return n;
}

// 输出格式：mv[i] = {x0,y0,x1,y1}
static int boardLegal(const int b[25], int color, int dice, int mv[12][4]) {
    int nums[2];
    int nn = boardNumbers(b, color, dice, nums);
    const int dr[3] = {0, 1, 1};
    const int dc[3] = {1, 0, 1};
    int n = 0;
    for (int t = 0; t < nn; ++t) {
        int num = nums[t];
        for (int i = 0; i < 25; ++i) {
            int v = b[i];
            if (v == 0) continue;
            if (!((v > 0) == (color == 0))) continue;
            if ((v > 0 ? v : -v) != num) continue;
            int r = i / 5, c = i % 5;
            for (int k = 0; k < 3; ++k) {
                int r1 = (color == 0) ? r + dr[k] : r - dr[k];
                int c1 = (color == 0) ? c + dc[k] : c - dc[k];
                if (r1 < 0 || r1 > 4 || c1 < 0 || c1 > 4) continue;
                mv[n][0] = r; mv[n][1] = c; mv[n][2] = r1; mv[n][3] = c1;
                ++n;
                if (n >= 12) return n;
            }
        }
    }
    return n;
}

static void greedyMove(const int board[25], int color, int dice,
                       int& x0, int& y0, int& x1, int& y1) {
    int mv[12][4];
    int n = boardLegal(board, color, dice, mv);
    if (n <= 0) {                       // 理论上不会发生；只能给个占位
        x0 = y0 = x1 = y1 = 0;
        return;
    }
    const int goalR = (color == 0) ? 4 : 0;
    const int goalC = (color == 0) ? 4 : 0;
    int best = 0, bestKey = -1000000;
    for (int i = 0; i < n; ++i) {
        int r1 = mv[i][2], c1 = mv[i][3];
        int win = (r1 == goalR && c1 == goalC) ? 1 : 0;
        int eat = (board[r1 * 5 + c1] != 0) ? 1 : 0;
        int dist = (color == 0) ? (8 - r1 - c1) : (r1 + c1);
        int key = win * 1000 + eat * 100 + dist;
        if (key > bestKey) { bestKey = key; best = i; }
    }
    x0 = mv[best][0]; y0 = mv[best][1]; x1 = mv[best][2]; y1 = mv[best][3];
}

#ifndef EWN_GUI_NO_MAIN
// ---------------------------------------------------------------- 协议
int main(int argc, char** argv) {
    // EWN_HAND=1：走手写启发式评估（造深搜型假想敌用），不需要加载网络权重
    {
        const char* h = getenv("EWN_HAND");
        g_hand = (h && atoi(h) != 0);
        if (getenv("EWN_DEBUG")) fprintf(stderr, "[dbg] hand=%d\n", (int)g_hand);
        const char* pn = getenv("EWN_PRUNE");
        if (pn) g_prune = atoi(pn);
        const char* pl = getenv("EWN_LAYOUT");      // 仅本地实验：覆盖布局码
        if (pl) { int v = atoi(pl); if (v >= 0 && v < 720) MY_LAYOUT_CODE = v; }
        const char* p1 = getenv("EWN_NET1ONLY");     // 仅本地实验
        if (p1 && atoi(p1) != 0) net::g_use2 = false;
        const char* pb = getenv("EWN_BLEND");
        if (pb) { float w = (float)atof(pb); if (w >= 0.0f && w <= 1.0f) g_blend = w; }
    }
    bool netsOk = g_hand ? false : (net::init() && net::init2());

    if (argc > 1 && strcmp(argv[1], "selfplay") == 0) {
        if (!netsOk && !g_hand) { printf("weights not loaded\n"); return 1; }
        int games = argc > 2 ? atoi(argv[2]) : 50;
        int kA = argc > 3 ? atoi(argv[3]) : 0;
        int kB = argc > 4 ? atoi(argv[4]) : 0;
        unsigned seed = argc > 5 ? (unsigned)atoi(argv[5]) : 1u;
        int budget = argc > 6 ? atoi(argv[6]) : 0;
        int depthA = argc > 7 ? atoi(argv[7]) : 2;
        int depthB = argc > 8 ? atoi(argv[8]) : -1;
        int pruneA = argc > 9 ? atoi(argv[9]) : 0;
        int pruneB = argc > 10 ? atoi(argv[10]) : 0;
        return runSelfplay(games, kA, kB, seed, budget, depthA, depthB, pruneA, pruneB);
    }

    // 调试模式：读 "color dice b0..b24" 每行，输出选中的着法（用于与 Python 对拍决策）
    if (argc > 1 && strcmp(argv[1], "ask") == 0) {
        int color, dice, board[25];
        while (true) {
            if (scanf("%d %d", &color, &dice) != 2) return 0;
            bool ok = true;
            for (int i = 0; i < 25; ++i)
                if (scanf("%d", &board[i]) != 1) ok = false;
            if (!ok) return 0;
            int x0, y0, x1, y1;
            greedyMove(board, color, dice, x0, y0, x1, y1);
            St s;
            if ((netsOk || g_hand) && boardToState(board, color, s)) {
                int pcs[6], drs[6];
                int n = legalMoves(s, dice, pcs, drs);
                if (n > 1) {
                    int idx = chooseMove(s, pcs, drs, n, 2);
                    int fromCell = s.my[pcs[idx]];
                    int toCell = fromCell + drs[idx];
                    int a = (color == 0) ? fromCell : (24 - fromCell);
                    int b2 = (color == 0) ? toCell : (24 - toCell);
                    x0 = a / 5; y0 = a % 5; x1 = b2 / 5; y1 = b2 % 5;
                }
            }
            printf("%d %d %d %d\n", x0, y0, x1, y1);
            fflush(stdout);
        }
    }

    // 调试模式：读一行 JSON，打印解析结果（排查协议问题用）
    if (argc > 1 && strcmp(argv[1], "parse") == 0) {
        std::string s2;
        char buf[65536];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), stdin)) > 0) s2.append(buf, n);
        JVal r;
        bool ok = parseJSON(s2, r);
        fprintf(stderr, "parse=%d size=%zu errpos=%zu\n", (int)ok, s2.size(), g_err);
        if (!ok) { size_t a = g_err > 30 ? g_err - 30 : 0; fprintf(stderr, "  around: %s\n", s2.substr(a, 70).c_str()); }
        if (!ok) return 1;
        const JVal* lg = r.get("log");
        fprintf(stderr, "log: %s size=%zu\n", lg ? "ok" : "null", lg ? lg->a.size() : 0);
        if (!lg || lg->a.empty()) return 1;
        const JVal* lt = &lg->a.back();
        const JVal* jo = lt->get("output");
        fprintf(stderr, "last.output: %s\n", jo ? "ok" : "null");
        const JVal* ct = jo ? jo->get("content") : nullptr;
        fprintf(stderr, "content: %s type=%d keys=%zu\n", ct ? "ok" : "null",
                ct ? ct->type : -1, ct ? ct->o.size() : 0);
        if (ct) {
            const JVal* a0 = ct->get("0");
            const JVal* a1 = ct->get("1");
            fprintf(stderr, "has0=%d has1=%d\n", a0 ? 1 : 0, a1 ? 1 : 0);
            const JVal* q = a0 ? a0 : a1;
            if (q) {
                const JVal* ph2 = q->get("phase");
                fprintf(stderr, "phase=%s color=%d dice=%d board=%s\n",
                        ph2 && ph2->type == JVal::STR ? ph2->s.c_str() : "(none)",
                        q->get("color") ? q->get("color")->asInt() : -1,
                        q->get("dice") ? q->get("dice")->asInt() : -1,
                        q->get("board") ? "ok" : "null");
            }
        }
        return 0;
    }

    // 调试模式：打印每个候选着法的估值（和 Python action_values 对拍用）
    if (argc > 1 && strcmp(argv[1], "eval") == 0) {
        int color, dice, board[25];
        while (true) {
            if (scanf("%d %d", &color, &dice) != 2) return 0;
            bool ok = true;
            for (int i = 0; i < 25; ++i)
                if (scanf("%d", &board[i]) != 1) ok = false;
            if (!ok) return 0;
            St s;
            boardToState(board, color, s);
            int pcs[6], drs[6];
            int n = legalMoves(s, dice, pcs, drs);
            printf("%d", n);
            for (int i = 0; i < n; ++i) {
                St child;
                bool win = false;
                applyMove(s, pcs[i], drs[i], child, win);
                float v;
                if (win) v = 1.0f;
                else {
                    St flipped = flip(child);
                    v = 1.0f - searchValue(flipped, 1);
                }
                printf(" %.6f", v);
            }
            printf("\n");
            fflush(stdout);
        }
    }

    // 正式模式：读到 JSON 括号闭合就停（而不是读到 EOF）
    // 这样即使 Botzone 勾了"长时运行"、stdin 不关闭，也不会死等超时。
    std::string line;
    {
        int depth = 0;
        bool inStr = false, esc = false, started = false;
        int ch;
        while ((ch = fgetc(stdin)) != EOF) {
            char c = (char)ch;
            line.push_back(c);
            if (inStr) {
                if (esc) esc = false;
                else if (c == '\\') esc = true;
                else if (c == '"') inStr = false;
                continue;
            }
            if (c == '"') { inStr = true; continue; }
            if (c == '{' || c == '[') { ++depth; started = true; }
            else if (c == '}' || c == ']') {
                --depth;
                if (started && depth <= 0) break;      // 顶层对象结束
            }
        }
    }
    JVal root;
    if (!parseJSON(line, root)) {
        printf("{\"code\":%d,\"debug\":\"v4 L:parseFail\"}\n", MY_LAYOUT_CODE);
        return 0;
    }
    // ---- 两种输入协议 ----
    // ① Botzone 真实协议（爱恩斯坦棋用的就是它）：
    //      {"requests":[给过我的每一次请求…], "responses":[我之前的回复…]}
    //    请求对象是**扁平的**：{"phase":"layout","color":0,"region":[...]}
    //    或 {"phase":"move","color":0,"dice":1,"board":[[..]],...}，没有 "0"/"1" 外层。
    // ② 本地 botsim / judger.cpp 风格：
    //      {"log":[{"output":{"command":"request","content":{"0":{…},"1":{…}}}}, …]}
    const JVal* req = nullptr;
    const JVal* jreq = root.get("requests");
    if (jreq && jreq->type == JVal::ARR && !jreq->a.empty()) {
        req = &jreq->a.back();                 // 最后一个请求就是要我回答的
    } else {
        const JVal* log = root.get("log");
        if (!log || log->type != JVal::ARR || log->a.empty()) {
            printf("{\"code\":%d,\"debug\":\"v4 L:noInput\"}\n", MY_LAYOUT_CODE);
            return 0;
        }
        // 从后往前找最近一个 request 帧（不假设 log.back() 就是请求）
        bool layoutFrame = false;
        for (int i = (int)log->a.size() - 1; i >= 0; --i) {
            const JVal* o = log->a[i].get("output");
            if (!o) continue;
            const JVal* ct = o->get("content");
            if (!ct || ct->type != JVal::OBJ) continue;
            const JVal* a0 = ct->get("0");
            const JVal* a1 = ct->get("1");
            req = a0 ? a0 : a1;
            layoutFrame = (a0 && a1);          // 布局请求：两方一起
            break;
        }
        if (layoutFrame) {
            printf("{\"code\":%d,\"debug\":\"v4 L:layoutFrame\"}\n", MY_LAYOUT_CODE);
            return 0;
        }
    }
    if (!req) {
        printf("{\"code\":%d,\"debug\":\"v4 L:noReq\"}\n", MY_LAYOUT_CODE);
        return 0;
    }

    // 只有"确实没有 dice"时才当布局响应；其余一律按走子请求回答
    const JVal* jd = req->get("dice");
    if (!jd) {
        printf("{\"code\":%d,\"debug\":\"v4 L:noDice\"}\n", MY_LAYOUT_CODE);
        return 0;
    }

    int color = req->get("color") ? req->get("color")->asInt() : 0;
    int dice = jd->asInt();
    int board[25];
    for (int i = 0; i < 25; ++i) board[i] = 0;
    const JVal* jb = req->get("board");
    if (jb && jb->type == JVal::ARR) {
        for (int r = 0; r < 5 && r < (int)jb->a.size(); ++r) {
            const JVal& row = jb->a[r];
            for (int c = 0; c < 5 && c < (int)row.a.size(); ++c)
                board[r * 5 + c] = row.a[c].asInt();
        }
    }

    double t0 = nowMs();
    double budget = SEARCH_BUDGET_MS;
    {
        const char* e = getenv("EWN_BUDGET");            // 仅本地实验用
        if (e) { double v = atof(e); if (v > 0) budget = v; }
    }
    g_deadline = t0 + budget;                            // 超时保护：到点就用已算出的最好着法
    int x0, y0, x1, y1;
    greedyMove(board, color, dice, x0, y0, x1, y1);     // 先算一个保底合法着法

    int nLegal = 0, branch = 0;                          // branch: 0=贪心保底 1=搜索
    // 搜索深度：默认 2；环境变量 EWN_DEPTH 可覆盖（仅本地实验用，Botzone 上不设即默认）
    int depth = 2;   // v6 配置：depth2、不剪枝、不加深（回归用）
    {
        const char* e = getenv("EWN_DEPTH");
        if (e) { int v = atoi(e); if (v >= 1 && v <= 4) depth = v; }
    }
    St s;
    if ((netsOk || g_hand) && dice >= 1 && dice <= 6 && boardToState(board, color, s)) {
        int pcs[6], drs[6];
        int n = legalMoves(s, dice, pcs, drs);
        nLegal = n;
        if (n > 1) {
            // v6 配置：depth2、prune=0（不剪枝）、partK=0（不加深）。
            // 这是天梯上拿到 1081.75 的那一版行为，已用决策对拍确认逐位一致。
            // 布局：默认返回 637；EWN_LAYOUT 可覆盖（仅本地实验）
            int partK = 0;
            const char* pk = getenv("EWN_PARTK");       // 仅本地实验用
            if (pk) partK = atoi(pk);
            int idx = chooseMove(s, pcs, drs, n, depth, partK);
            int fromCell = s.my[pcs[idx]];
            int toCell = fromCell + drs[idx];
            int a = (color == 0) ? fromCell : (24 - fromCell);
            int b2 = (color == 0) ? toCell : (24 - toCell);
            x0 = a / 5; y0 = a % 5; x1 = b2 / 5; y1 = b2 % 5;
            branch = 1;
        }
    }

    // debug 字段会原样显示在 Botzone 的回放页里，用来远程诊断
    printf("{\"x0\":%d,\"y0\":%d,\"x1\":%d,\"y1\":%d,"
           "\"debug\":\"v4 e%d c%d d%d n%d b%d %.0fms\"}\n",
           x0, y0, x1, y1, net::g_ready2 ? 1 : 0, color, dice, nLegal, branch, nowMs() - t0);
    return 0;
}

#endif  // EWN_GUI_NO_MAIN
