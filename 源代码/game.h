#pragma once
// 爱恩斯坦棋规则 + 存档
// 坐标沿用原 TheFinalProject：x = 列(1..5)，y = 行(1..5)，格子编号 = 6*y + x
// 存档格式与原项目完全一致，旧存档可以直接读。
#include <cstdio>
#include <cstring>

namespace ewn {

inline int sideOf(int v) { return v > 0 ? 0 : (v < 0 ? 1 : -1); }

struct Game {
    int grid[6][6];
    int pieces[2][7];
    int side;       // 0=红 1=蓝
    int dice;       // 1..6
    bool rolled;    // 已掷骰但未走
    int winner;     // -1 未结束，0/1 胜方

    Game() { reset(); }

    void clear() {
        std::memset(grid, 0, sizeof(grid));
        std::memset(pieces, 0, sizeof(pieces));
        side = 0;
        dice = 0;
        rolled = false;
        winner = -1;
    }

    // 红方左上 L 形，蓝方右下 L 形
    void reset() {
        clear();
        int c1 = 1, c2 = 1;
        for (int y = 1; y <= 5; ++y) {
            for (int x = 1; x <= 5; ++x) {
                if (x + y <= 4) {
                    grid[y][x] = c1;
                    pieces[0][c1] = 6 * y + x;
                    ++c1;
                } else if (x + y >= 8) {
                    grid[y][x] = -c2;
                    pieces[1][c2] = 6 * y + x;
                    ++c2;
                }
            }
        }
    }

    // 掷骰之后可以动的棋子：同号在 → 动同号；同号不在 → 最近的上下两号。
    // 规则允许移动到有棋子的格子并吃掉它（无论敌我），所以只要棋子不在终点，
    // 就至少有一个合法落点，不会"无子可动"，也不存在和棋。
    int allowed(int d, int s, int out[2]) const {
        int rn = 0;
        if (pieces[s][d] != 0) {
            out[rn++] = d;
        } else {
            int lo = 0, hi = 0;
            for (int n = d - 1; n >= 1; --n)
                if (pieces[s][n] != 0) { lo = n; break; }
            for (int n = d + 1; n <= 6; ++n)
                if (pieces[s][n] != 0) { hi = n; break; }
            if (lo) out[rn++] = lo;
            if (hi) out[rn++] = hi;
        }
        return rn;
    }

    bool movable(int x, int y, int s, int d) const {
        if (x < 1 || x > 5 || y < 1 || y > 5) return false;
        if (sideOf(grid[y][x]) != s) return false;
        int out[2];
        int cnt = allowed(d, s, out);
        for (int i = 0; i < cnt; ++i)
            if (pieces[s][out[i]] == 6 * y + x) return true;
        return false;
    }

    // 0 合法；1 该处无己方棋子；2 本回合不能走这枚；3 走法不合法；4/5 坐标越界
    int check(int x1, int y1, int x2, int y2, int s, int d) const {
        if (x1 < 1 || x1 > 5 || y1 < 1 || y1 > 5) return 4;
        if (x2 < 1 || x2 > 5 || y2 < 1 || y2 > 5) return 5;
        if (sideOf(grid[y1][x1]) != s) return 1;
        int out[2];
        int cnt = allowed(d, s, out);
        bool fit = false;
        for (int i = 0; i < cnt; ++i)
            if (pieces[s][out[i]] == 6 * y1 + x1) fit = true;
        if (!fit) return 2;
        const int dx = x2 - x1, dy = y2 - y1;
        if (s == 0) {
            bool ok = (dx == 1 && dy == 1) || ((dx + dy) == 1 && dx * dy == 0);
            if (!ok) return 3;
        } else {
            bool ok = (dx == -1 && dy == -1) || ((dx + dy) == -1 && dx * dy == 0);
            if (!ok) return 3;
        }
        return 0;
    }

    void move(int x1, int y1, int x2, int y2) {
        int cap = grid[y2][x2];
        if (cap) pieces[sideOf(cap)][cap > 0 ? cap : -cap] = 0;
        int v = grid[y1][x1];
        grid[y2][x2] = v;
        grid[y1][x1] = 0;
        pieces[side][v > 0 ? v : -v] = 6 * y2 + x2;
    }

    // 红方站上 (5,5)、蓝方站上 (1,1)，或把对方吃光
    int winnerNow() const {
        if (grid[5][5] > 0) return 0;
        if (grid[1][1] < 0) return 1;
        int r = 0, b = 0;
        for (int n = 1; n <= 6; ++n) {
            if (pieces[0][n]) ++r;
            if (pieces[1][n]) ++b;
        }
        if (r == 0) return 1;
        if (b == 0) return 0;
        return -1;
    }

    int aliveCount(int s) const {
        int n = 0;
        for (int k = 1; k <= 6; ++k)
            if (pieces[s][k]) ++n;
        return n;
    }

    void rebuild() {
        std::memset(pieces, 0, sizeof(pieces));
        for (int y = 1; y <= 5; ++y)
            for (int x = 1; x <= 5; ++x) {
                int v = grid[y][x];
                if (v) {
                    int num = v > 0 ? v : -v;
                    pieces[sideOf(v)][num] = 6 * y + x;
                }
            }
    }

    // ---------------------------------------------------------------- 存档
    bool save(const char* path) const {
        FILE* f = std::fopen(path, "w");
        if (!f) return false;
        std::fprintf(f, "EINSTEIN 1\n");
        std::fprintf(f, "%d %d %d\n", side, dice, rolled ? 1 : 0);
        for (int y = 1; y <= 5; ++y) {
            for (int x = 1; x <= 5; ++x)
                std::fprintf(f, "%d%c", grid[y][x], x == 5 ? '\n' : ' ');
        }
        std::fclose(f);
        return true;
    }

    // 沿用原项目的校验：格式、行动方、骰点、棋子编号重复、双方存活、是否已分胜负
    bool load(const char* path, const char** err = nullptr) {
        auto fail = [&](const char* e) { if (err) *err = e; return false; };
        FILE* f = std::fopen(path, "r");
        if (!f) return fail("存档文件不存在或无法打开");

        char magic[32] = {0};
        int ver = 0;
        if (std::fscanf(f, "%31s %d", magic, &ver) != 2 || std::strcmp(magic, "EINSTEIN") != 0 || ver != 1) {
            std::fclose(f);
            return fail("存档格式不正确");
        }

        int s = 0, d = 0, r = 0;
        if (std::fscanf(f, "%d %d %d", &s, &d, &r) != 3) {
            std::fclose(f);
            return fail("存档内容不完整");
        }

        int tmp[6][6];
        std::memset(tmp, 0, sizeof(tmp));
        for (int y = 1; y <= 5; ++y)
            for (int x = 1; x <= 5; ++x)
                if (std::fscanf(f, "%d", &tmp[y][x]) != 1) {
                    std::fclose(f);
                    return fail("存档内容残缺");
                }
        std::fclose(f);

        if (s != 0 && s != 1) return fail("存档的行动方非法");
        if (r != 0 && r != 1) return fail("存档的掷骰标志非法");
        if (r == 1 && (d < 1 || d > 6)) return fail("存档的骰点非法");

        int cnt[2][7];
        std::memset(cnt, 0, sizeof(cnt));
        for (int y = 1; y <= 5; ++y)
            for (int x = 1; x <= 5; ++x) {
                int v = tmp[y][x];
                if (v < -6 || v > 6) return fail("存档出现非法棋子编号");
                if (v && ++cnt[sideOf(v)][v > 0 ? v : -v] > 1) return fail("存档出现重复棋子");
            }
        int red = 0, blue = 0;
        for (int n = 1; n <= 6; ++n) {
            if (cnt[0][n]) ++red;
            if (cnt[1][n]) ++blue;
        }
        if (red == 0 || blue == 0) return fail("存档中有一方已无棋子");
        if (tmp[5][5] > 0 || tmp[1][1] < 0) return fail("该存档对应的对局已经结束");

        std::memcpy(grid, tmp, sizeof(grid));
        side = s;
        dice = d;
        rolled = (r != 0);
        winner = -1;
        rebuild();
        return true;
    }
};

}  // namespace ewn
