// 爱恩斯坦棋 —— 人机对弈 GUI
// 规则与存档：game.h（沿用 TheFinalProject 的坐标与存档格式）
// AI：core/bot.cpp 里的原样内核（双模型集成 + depth2），保证与线上 bot 同棋力
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include "game.h"

#define EWN_GUI_NO_MAIN
#include "core/bot.cpp"

using namespace ewn;

// ---------------------------------------------------------------- 界面状态
namespace ui {

static Game g;
static int humanSide = 0;      // 人执红（先手）
static int aiSide = 1;

// 难度档位：0 入门 / 1 简单 / 2 困难（默认）/ 3 专家
static int difficulty = 2;

static const char* difficultyName(int d) {
    switch (d) {
        case 0: return "入门";
        case 1: return "简单";
        case 3: return "专家";
        default: return "困难";
    }
}

// ---------------------------------------------------------------- 复盘
struct ReplayStep {
    int side, dice;         // 走子方（0=红 1=蓝）与骰点
    int x1, y1, x2, y2;     // 走子
    int captured;           // 被吃的棋子（带符号，0=没吃）
    int grid[6][6];         // 走完这步后的棋盘快照
};

static std::vector<ReplayStep> history;   // 本局走子历史
static bool replayMode = false;           // 是否在复盘
static int replayIdx = 0;                 // 当前显示第几步（0=初始局面）
static Game replayBackup;                 // 进入复盘前的对局现场
static Game replayInitial;                // 本局初始局面

static int selX = 0, selY = 0;          // 0 表示未选中
static int lastX1 = 0, lastY1 = 0, lastX2 = 0, lastY2 = 0;
static bool netsOk = false;
static bool pendingAI = false;
static std::wstring status;
static HFONT fontBig = nullptr, fontNum = nullptr, fontMid = nullptr;
static HWND hwndMain = nullptr;

const int CELL = 96;
const int BX = 40, BY = 100;
const int WIN_W = 760, WIN_H = 664;
const int PANEL_X = BX + 5 * CELL + 34;

static bool inited = false;

// 源码是 UTF-8，Win32 的 W 系接口要 UTF-16
static std::wstring toW(const char* u8) {
    if (!u8 || !*u8) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, u8, -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, u8, -1, &w[0], n);
    return w;
}
static std::wstring toW(const std::string& s) { return toW(s.c_str()); }

// UTF-16 -> UTF-8（存盘路径用）
static std::string U8(const wchar_t* w) {
    if (!w || !*w) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string out(n > 0 ? n - 1 : 0, '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w, -1, &out[0], n, nullptr, nullptr);
    return out;
}

static void setStatus(const std::string& s) { status = toW(s); }
}  // namespace ui

using ui::CELL;
using ui::BX;
using ui::BY;
using ui::PANEL_X;
using ui::WIN_W;
using ui::WIN_H;
using ui::toW;
using ui::U8;

// ---------------------------------------------------------------- AI
static bool aiChooseMove(int& x1, int& y1, int& x2, int& y2) {
    int board[25];
    for (int y = 1; y <= 5; ++y)
        for (int x = 1; x <= 5; ++x)
            board[(y - 1) * 5 + (x - 1)] = ui::g.grid[y][x];

    const int color = ui::g.side;
    St s;
    if (!boardToState(board, color, s)) return false;

    // 候选着法按界面规则生成：允许吃掉目标格上的棋子（无论敌我），与人类玩家完全一致
    int cand[2];
    const int nc = ui::g.allowed(ui::g.dice, color, cand);
    if (nc <= 0) return false;

    static const int dx[3] = {1, 0, 1}, dy[3] = {0, 1, 1};
    int pcs[6], drs[6], n = 0;
    for (int i = 0; i < nc; ++i) {
        const int p = cand[i];
        const int cell = ui::g.pieces[color][p];
        const int px = cell % 6, py = cell / 6;
        const int fcell = s.my[p];
        for (int k = 0; k < 3; ++k) {
            const int nx = px + (color == 0 ? dx[k] : -dx[k]);
            const int ny = py + (color == 0 ? dy[k] : -dy[k]);
            if (ui::g.check(px, py, nx, ny, color, ui::g.dice) != 0) continue;
            const int absTo = (ny - 1) * 5 + (nx - 1);
            const int fto = (color == 0) ? absTo : (24 - absTo);
            pcs[n] = p;
            drs[n] = fto - fcell;
            ++n;
        }
    }
    if (n <= 0) return false;

    int idx = 0;
    if (n > 1) {
        // 难度 → 评估器 + 搜索深度
        //   入门：手写 L2（切比雪夫距离贪心）+ depth1
        //   简单：手写 L1（完整手写评估）+ depth2
        //   困难：神经网络 + depth2（与线上 bot 同棋力）
        //   专家：神经网络 + depth3（更强，思考约 0.8~1.5 秒）
        const bool useNet = (ui::difficulty >= 2);
        int depth = 2;
        double budget = 700.0;
        g_hand = false;
        g_prune = 0;
        g_handLevel = 1;
        switch (ui::difficulty) {
            case 0: g_hand = true; g_handLevel = 2; depth = 1; break;
            case 1: g_hand = true; g_handLevel = 1; depth = 2; break;
            case 3: depth = 3; budget = 1500.0; break;
            default: depth = 2; break;
        }
        if (useNet && !ui::netsOk) {
            idx = 0;                      // 权重没加载（极少发生）：退回第一个候选
        } else {
            g_deadline = nowMs() + budget;
            idx = chooseMove(s, pcs, drs, n, depth, 0);
            g_deadline = 0.0;
            if (idx < 0 || idx >= n) idx = 0;
        }
        g_hand = false;
    }

    const int from = s.my[pcs[idx]];
    const int to = from + drs[idx];
    const int af = (color == 0) ? from : 24 - from;
    const int at = (color == 0) ? to : 24 - to;
    x1 = af % 5 + 1; y1 = af / 5 + 1;
    x2 = at % 5 + 1; y2 = at / 5 + 1;
    return true;
}

// ---------------------------------------------------------------- 复盘
static void showReplayStep(int idx) {
    const int total = (int)ui::history.size();
    if (idx < 0) idx = 0;
    if (idx > total) idx = total;
    ui::replayIdx = idx;

    Game view;
    if (idx == 0) {
        view = ui::replayInitial;
        view.winner = -1;
        view.side = 0;
        view.dice = 0;
        view.rolled = false;
        ui::lastX1 = ui::lastY1 = ui::lastX2 = ui::lastY2 = 0;
    } else {
        const ui::ReplayStep& st = ui::history[idx - 1];
        std::memcpy(view.grid, st.grid, sizeof(view.grid));
        view.rebuild();
        view.side = st.side;
        view.dice = st.dice;
        view.rolled = true;
        view.winner = view.winnerNow();
        ui::lastX1 = st.x1; ui::lastY1 = st.y1;
        ui::lastX2 = st.x2; ui::lastY2 = st.y2;
    }
    ui::g = view;
    ui::selX = ui::selY = 0;

    char buf[112];
    std::snprintf(buf, sizeof(buf), "复盘 第 %d/%d 步  （←→ 切换，Home/End 首末，Esc 退出）",
                  idx, total);
    ui::setStatus(buf);
}

static void enterReplay(HWND hwnd) {
    if (ui::history.empty()) { ui::setStatus("还没有可复盘的对局"); return; }
    ui::replayBackup = ui::g;
    ui::replayMode = true;
    showReplayStep(0);
    InvalidateRect(hwnd, nullptr, FALSE);
}

static void exitReplay(HWND hwnd) {
    if (!ui::replayMode) return;
    ui::g = ui::replayBackup;
    ui::replayMode = false;
    ui::replayIdx = 0;
    ui::setStatus("已退出复盘");
    InvalidateRect(hwnd, nullptr, FALSE);
}

// 对局结束把本局落盘（复盘文件格式见 loadReplay）
static bool saveReplayTo(const char* name) {
    if (ui::history.empty()) return false;
    FILE* f = std::fopen(name, "w");
    if (!f) return false;

    std::fprintf(f, "EINSTEIN_REPLAY 1\n");
    std::fprintf(f, "%d %d\n", (int)ui::history.size(), ui::g.winner);
    // 初始局面（复盘第 0 步用）
    for (int i = 0; i < 25; ++i) {
        int y = i / 5 + 1, x = i % 5 + 1;
        std::fprintf(f, "%d%s", ui::replayInitial.grid[y][x], i == 24 ? "\n" : " ");
    }
    for (const auto& s : ui::history) {
        std::fprintf(f, "%d %d %d %d %d %d %d", s.side, s.dice, s.x1, s.y1, s.x2, s.y2, s.captured);
        for (int i = 0; i < 25; ++i) {
            int y = i / 5 + 1, x = i % 5 + 1;
            std::fprintf(f, " %d", s.grid[y][x]);
        }
        std::fprintf(f, "\n");
    }
    std::fclose(f);
    return true;
}

static void saveReplay() {
    if (ui::history.empty()) return;
    CreateDirectoryW(L"replays", nullptr);
    SYSTEMTIME st;
    GetLocalTime(&st);
    char name[96];
    std::snprintf(name, sizeof(name), "replays\\replay_%04d%02d%02d_%02d%02d%02d.txt",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    if (saveReplayTo(name))
        ui::setStatus((std::string("对局已存入 ") + name).c_str());
}

static bool loadReplay(const char* path, const char** err) {
    FILE* f = std::fopen(path, "r");
    if (!f) { if (err) *err = "文件不存在或无法打开"; return false; }
    char magic[64] = {0};
    int ver = 0;
    if (std::fscanf(f, "%63s %d", magic, &ver) != 2 ||
        std::strcmp(magic, "EINSTEIN_REPLAY") != 0 || ver != 1) {
        std::fclose(f);
        if (err) *err = "不是有效的复盘文件";
        return false;
    }
    int n = 0, winner = 0;
    if (std::fscanf(f, "%d %d", &n, &winner) != 2 || n < 0 || n > 2000) {
        std::fclose(f);
        if (err) *err = "复盘文件内容异常";
        return false;
    }

    Game init;
    for (int i = 0; i < 25; ++i) {
        int y = i / 5 + 1, x = i % 5 + 1;
        if (std::fscanf(f, "%d", &init.grid[y][x]) != 1) {
            std::fclose(f);
            if (err) *err = "复盘文件残缺";
            return false;
        }
    }
    init.rebuild();

    std::vector<ui::ReplayStep> h;
    h.reserve((size_t)n);
    for (int i = 0; i < n; ++i) {
        ui::ReplayStep s;
        if (std::fscanf(f, "%d %d %d %d %d %d %d",
                        &s.side, &s.dice, &s.x1, &s.y1, &s.x2, &s.y2, &s.captured) != 7) {
            std::fclose(f);
            if (err) *err = "复盘文件残缺";
            return false;
        }
        for (int k = 0; k < 25; ++k) {
            int y = k / 5 + 1, x = k % 5 + 1;
            if (std::fscanf(f, "%d", &s.grid[y][x]) != 1) {
                std::fclose(f);
                if (err) *err = "复盘文件残缺";
                return false;
            }
        }
        h.push_back(s);
    }
    std::fclose(f);

    ui::replayInitial = init;
    ui::history = h;
    (void)winner;
    return true;
}

// ---------------------------------------------------------------- 回合流程
static void beginTurn(HWND hwnd);

static void afterMove(HWND hwnd, int x1, int y1, int x2, int y2) {
    const int captured = ui::g.grid[y2][x2];    // 走子前的目标格（被吃的子）
    ui::g.move(x1, y1, x2, y2);
    ui::lastX1 = x1; ui::lastY1 = y1; ui::lastX2 = x2; ui::lastY2 = y2;
    ui::selX = ui::selY = 0;

    // 记录复盘：走子方、骰子、走子、被吃子、走完后的棋盘
    {
        ui::ReplayStep st;
        st.side = ui::g.side;        // move 后 side 还没切换，即走子方
        st.dice = ui::g.dice;
        st.x1 = x1; st.y1 = y1; st.x2 = x2; st.y2 = y2;
        st.captured = captured;
        std::memcpy(st.grid, ui::g.grid, sizeof(st.grid));
        ui::history.push_back(st);
    }

    int w = ui::g.winnerNow();
    if (w >= 0) {
        ui::g.winner = w;
        ui::g.rolled = false;
        ui::setStatus(w == ui::humanSide ? "你赢了！" : "AI 获胜 —— 再来一局？");
        saveReplay();                       // 落盘复盘
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }
    ui::g.side = 1 - ui::g.side;
    ui::g.rolled = false;
    beginTurn(hwnd);
}

static void beginTurn(HWND hwnd) {
    if (ui::g.winner >= 0) return;

    ui::g.dice = 1 + (rand() % 6);
    ui::g.rolled = true;
    ui::selX = ui::selY = 0;

    {
        FILE* lf = getenv("EWN_LOG") ? fopen("click.log", "a") : nullptr;
        if (lf) {
            fprintf(lf, "[turn pid=%lu] side=%d dice=%d\n",
                    (unsigned long)GetCurrentProcessId(), ui::g.side, ui::g.dice);
            fclose(lf);
        }
    }

    ui::pendingAI = (ui::g.side == ui::aiSide);
    if (ui::pendingAI) {
        ui::setStatus("AI 思考中…");
        SetTimer(hwnd, 1, 60, nullptr);
    } else {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "轮到你（%s），骰子 %d 点 —— 点棋子再点目标格",
                      ui::humanSide == 0 ? "红" : "蓝", ui::g.dice);
        ui::setStatus(buf);
    }
    InvalidateRect(hwnd, nullptr, FALSE);
}

static void doAIMove(HWND hwnd) {
    if (ui::g.winner >= 0 || ui::g.side != ui::aiSide) return;
    int x1, y1, x2, y2;
    if (!aiChooseMove(x1, y1, x2, y2)) {
        // 规则下不会发生（只要 AI 有子就一定有合法落点），这里只是兜底
        ui::g.winner = ui::humanSide;
        ui::setStatus("AI 无法行棋，你赢了");
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }
    afterMove(hwnd, x1, y1, x2, y2);
}

// ---------------------------------------------------------------- 绘制
static void drawPiece(HDC dc, int cx, int cy, int num, int side, bool selected) {
    const int R = 34;
    HBRUSH br = CreateSolidBrush(side == 0 ? RGB(198, 56, 43) : RGB(38, 110, 190));
    HPEN pen = CreatePen(PS_SOLID, selected ? 4 : 2,
                         selected ? RGB(255, 214, 64) : RGB(24, 24, 28));
    HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
    Ellipse(dc, cx - R, cy - R, cx + R, cy + R);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(br);
    DeleteObject(pen);

    char buf[8];
    std::snprintf(buf, sizeof(buf), "%d", num);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    HGDIOBJ of = SelectObject(dc, ui::fontBig);
    RECT r{cx - R, cy - R + 2, cx + R, cy + R};
    DrawTextW(dc, toW(buf).c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, of);
}

static void paint(HDC dc, int cw, int ch) {
    // 背景
    HBRUSH bg = CreateSolidBrush(RGB(28, 30, 38));
    RECT all{0, 0, cw, ch};
    FillRect(dc, &all, bg);
    DeleteObject(bg);

    // 标题
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(236, 238, 244));
    HGDIOBJ of = SelectObject(dc, ui::fontMid);
    RECT tr{BX, 40, cw - 20, 92};
    DrawTextW(dc, toW("爱恩斯坦棋 · 人机对弈").c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, of);

    const bool humanTurn = (ui::g.side == ui::humanSide && ui::g.winner < 0 && !ui::replayMode);
    int mov[2] = {0, 0};
    int nmov = humanTurn ? ui::g.allowed(ui::g.dice, ui::g.side, mov) : 0;

    for (int y = 1; y <= 5; ++y) {
        for (int x = 1; x <= 5; ++x) {
            const int left = BX + (x - 1) * CELL;
            const int top = BY + (y - 1) * CELL;
            RECT rc{left, top, left + CELL, top + CELL};

            COLORREF base = ((x + y) & 1) ? RGB(64, 68, 82) : RGB(52, 56, 68);
            if ((x == 5 && y == 5) || (x == 1 && y == 1)) base = ((x + y) & 1) ? RGB(70, 60, 46) : RGB(58, 50, 40);
            HBRUSH b = CreateSolidBrush(base);
            FillRect(dc, &rc, b);
            DeleteObject(b);

            HPEN gp = CreatePen(PS_SOLID, 1, RGB(90, 95, 110));
            HGDIOBJ op = SelectObject(dc, gp);
            HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
            Rectangle(dc, left, top, left + CELL, top + CELL);
            SelectObject(dc, op);
            SelectObject(dc, ob);
            DeleteObject(gp);

            // 上一手：起点/终点淡标记
            if ((x == ui::lastX1 && y == ui::lastY1) || (x == ui::lastX2 && y == ui::lastY2)) {
                HBRUSH hb = CreateSolidBrush(RGB(46, 54, 46));
                RECT ir{left + 3, top + 3, left + CELL - 3, top + CELL - 3};
                FrameRect(dc, &ir, hb);
                DeleteObject(hb);
            }

            const int v = ui::g.grid[y][x];
            const int cx = left + CELL / 2, cy = top + CELL / 2;

            if (v != 0) {
                const int s = sideOf(v);
                bool sel = (x == ui::selX && y == ui::selY);
                bool canMove = humanTurn && ui::g.movable(x, y, ui::humanSide, ui::g.dice);
                drawPiece(dc, cx, cy, v > 0 ? v : -v, s, sel);

                if (canMove && !sel) {
                    HPEN hp = CreatePen(PS_SOLID, 3, RGB(255, 214, 64));
                    HGDIOBJ op2 = SelectObject(dc, hp);
                    HGDIOBJ ob2 = SelectObject(dc, GetStockObject(NULL_BRUSH));
                    Ellipse(dc, cx - 36, cy - 36, cx + 36, cy + 36);
                    SelectObject(dc, op2);
                    SelectObject(dc, ob2);
                    DeleteObject(hp);
                }
            } else if (ui::selX && ui::g.check(ui::selX, ui::selY, x, y, ui::humanSide, ui::g.dice) == 0) {
                // 合法目标
                HBRUSH hb = CreateSolidBrush(RGB(90, 220, 120));
                HPEN hp = CreatePen(PS_SOLID, 3, RGB(90, 220, 120));
                HGDIOBJ ob2 = SelectObject(dc, GetStockObject(NULL_BRUSH));
                HGDIOBJ op2 = SelectObject(dc, hp);
                Ellipse(dc, cx - 14, cy - 14, cx + 14, cy + 14);
                SelectObject(dc, ob2);
                SelectObject(dc, op2);
                DeleteObject(hp);
                DeleteObject(hb);
            }
        }
    }

    // 对局结束：棋盘中央压一条横幅，明确写出结果
    if (ui::g.winner >= 0) {
        const char* text8 = "AI 获胜";
        COLORREF accent = RGB(232, 88, 72);
        if (ui::g.winner == ui::humanSide) {
            text8 = "你赢了！";
            accent = RGB(255, 214, 64);
        }

        const int bandH = 104;
        const int top = BY + 5 * CELL / 2 - bandH / 2;
        RECT band{BX, top, BX + 5 * CELL, top + bandH};

        // 半透明感：先用深色实心条，再压上下两条亮线
        HBRUSH bb = CreateSolidBrush(RGB(18, 20, 26));
        FillRect(dc, &band, bb);
        DeleteObject(bb);
        HPEN edge = CreatePen(PS_SOLID, 2, accent);
        HGDIOBJ oe = SelectObject(dc, edge);
        MoveToEx(dc, band.left, band.top, nullptr);
        LineTo(dc, band.right, band.top);
        MoveToEx(dc, band.left, band.bottom - 1, nullptr);
        LineTo(dc, band.right, band.bottom - 1);
        SelectObject(dc, oe);
        DeleteObject(edge);

        HFONT hf = CreateFontW(46, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                               DEFAULT_PITCH, L"Microsoft YaHei");
        HGDIOBJ ofb = SelectObject(dc, hf);
        SetTextColor(dc, accent);
        RECT tr2{band.left, band.top, band.right, band.top + 62};
        DrawTextW(dc, toW(text8).c_str(), -1, &tr2, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, ofb);
        DeleteObject(hf);

        HFONT hfs = CreateFontW(22, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                                DEFAULT_PITCH, L"Microsoft YaHei");
        HGDIOBJ ofs = SelectObject(dc, hfs);
        SetTextColor(dc, RGB(170, 176, 190));
        RECT tr3{band.left + 8, band.top + 58, band.right - 8, band.bottom - 6};
        DrawTextW(dc, toW("按 Ctrl+N 或点「新局」再来一局").c_str(), -1, &tr3,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, ofs);
        DeleteObject(hfs);
    }

    // 坐标刻度（与原项目一致：x 列、y 行，1..5）
    SetTextColor(dc, RGB(150, 156, 170));
    HGDIOBJ of2 = SelectObject(dc, ui::fontNum);
    for (int i = 1; i <= 5; ++i) {
        char b1[8];
        std::snprintf(b1, sizeof(b1), "x=%d", i);
        RECT r1{BX + (i - 1) * CELL, BY - 26, BX + i * CELL, BY - 4};
        DrawTextW(dc, toW(b1).c_str(), -1, &r1, DT_CENTER | DT_SINGLELINE);
        std::snprintf(b1, sizeof(b1), "y=%d", i);
        RECT r2{BX - 40, BY + (i - 1) * CELL + CELL / 2 - 10, BX - 4, BY + (i - 1) * CELL + CELL / 2 + 10};
        DrawTextW(dc, toW(b1).c_str(), -1, &r2, DT_RIGHT | DT_SINGLELINE);
    }

    // 右侧面板
    const int px = PANEL_X;
    RECT pr{px - 6, BY, cw - 24, BY + 5 * CELL};
    HBRUSH pb = CreateSolidBrush(RGB(36, 39, 48));
    FillRect(dc, &pr, pb);
    DeleteObject(pb);

    SetTextColor(dc, RGB(200, 205, 216));
    RECT rl{px + 6, BY + 12, cw - 30, BY + 40};
    DrawTextW(dc, toW("本回合骰子").c_str(), -1, &rl, DT_LEFT | DT_SINGLELINE);

    RECT db{px + 8, BY + 46, px + 118, BY + 146};
    HBRUSH dbb = CreateSolidBrush(RGB(246, 246, 250));
    FillRect(dc, &db, dbb);
    DeleteObject(dbb);
    char dz[8];
    std::snprintf(dz, sizeof(dz), "%d", ui::g.rolled ? ui::g.dice : 0);
    SetTextColor(dc, RGB(30, 32, 40));
    HGDIOBJ of3 = SelectObject(dc, ui::fontBig);
    DrawTextW(dc, toW(dz).c_str(), -1, &db, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, of3);

    SetTextColor(dc, RGB(200, 205, 216));
    HGDIOBJ of4 = SelectObject(dc, ui::fontNum);
    int ty = BY + 170;
    auto line = [&](const std::string& s8) {
        const std::wstring s = toW(s8);
        RECT r{px + 6, ty, cw - 26, ty + 24};
        DrawTextW(dc, s.c_str(), -1, &r, DT_LEFT | DT_SINGLELINE);
        ty += 26;
    };
    line(std::string("你：") + (ui::humanSide == 0 ? "红方" : "蓝方"));
    line(std::string("AI：") + (ui::aiSide == 0 ? "红方" : "蓝方"));
    line(std::string("难度：") + ui::difficultyName(ui::difficulty));
    char cb[64];
    std::snprintf(cb, sizeof(cb), "红 %d 子 / 蓝 %d 子", ui::g.aliveCount(0), ui::g.aliveCount(1));
    line(cb);
    ty += 8;
    if (ui::replayMode) line("复盘模式");
    else if (ui::g.winner == ui::humanSide) line("结果：你赢了！");
    else if (ui::g.winner >= 0) line("结果：AI 获胜");
    else line(ui::g.side == ui::humanSide ? "你的回合" : "AI 回合");
    if (!ui::netsOk) {
        SetTextColor(dc, RGB(240, 170, 60));
        line("警告：权重未加载");
        SetTextColor(dc, RGB(200, 205, 216));
    }
    SelectObject(dc, of4);

    // 底部状态栏
    RECT sb{0, ch - 46, cw, ch};
    HBRUSH sbb = CreateSolidBrush(RGB(20, 22, 28));
    FillRect(dc, &sb, sbb);
    DeleteObject(sbb);
    SetTextColor(dc, RGB(210, 216, 228));
    HGDIOBJ of5 = SelectObject(dc, ui::fontNum);
    RECT st{BX - 12, ch - 46, cw - 20, ch};
    DrawTextW(dc, ui::status.c_str(), -1, &st, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, of5);
}

// ---------------------------------------------------------------- 存档对话框
static bool pickPath(bool save, wchar_t* out, DWORD n) {
    OPENFILENAMEW ofn;
    std::memset(&ofn, 0, sizeof(ofn));
    out[0] = 0;
    wcsncpy(out, L"einstein_save.txt", n - 1);
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = ui::hwndMain;
    // 注意：过滤器是 \0 分隔的多段字符串，且指针要一直有效到对话框结束，
    // 所以用持久化的静态缓冲，不能用临时对象（toW 会在第一个 \0 处截断）。
    static const std::wstring filter =
        toW("存档文件 (*.txt)") + std::wstring(1, L'\0') + toW("*.txt") + std::wstring(1, L'\0') +
        toW("所有文件") + std::wstring(1, L'\0') + toW("*.*") + std::wstring(1, L'\0');
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = out;
    ofn.nMaxFile = n;
    ofn.Flags = OFN_PATHMUSTEXIST | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    return save ? GetSaveFileNameW(&ofn) != 0 : GetOpenFileNameW(&ofn) != 0;
}

static void doSave(HWND hwnd) {
    wchar_t path[MAX_PATH];
    if (!pickPath(true, path, MAX_PATH)) return;
    const std::string u8 = U8(path);
    if (ui::g.save(u8.c_str())) ui::setStatus("已保存到 " + u8);
    else ui::setStatus("保存失败：无法写入文件");
    InvalidateRect(hwnd, nullptr, FALSE);
}

static void doLoad(HWND hwnd) {
    wchar_t path[MAX_PATH];
    if (!pickPath(false, path, MAX_PATH)) return;
    const std::string u8 = U8(path);
    const char* err = nullptr;
    if (!ui::g.load(u8.c_str(), &err)) {
        ui::setStatus(std::string("读取失败：") + (err ? err : "未知错误"));
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }
    ui::selX = ui::selY = 0;
    ui::lastX1 = ui::lastY1 = ui::lastX2 = ui::lastY2 = 0;
    ui::pendingAI = false;
    if (!ui::g.rolled) beginTurn(hwnd);
    else if (ui::g.side == ui::aiSide) {
        ui::pendingAI = true;
        SetTimer(hwnd, 1, 80, nullptr);
    } else {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "读档成功：轮到你，骰子 %d 点", ui::g.dice);
        ui::setStatus(buf);
    }
    InvalidateRect(hwnd, nullptr, FALSE);
}

static void doNew(HWND hwnd) {
    KillTimer(hwnd, 1);
    ui::g.reset();
    ui::selX = ui::selY = 0;
    ui::lastX1 = ui::lastY1 = ui::lastX2 = ui::lastY2 = 0;
    ui::pendingAI = false;
    ui::history.clear();
    ui::replayMode = false;
    ui::replayIdx = 0;
    ui::replayInitial = ui::g;   // 记录初始局面，供复盘第 0 步显示
    beginTurn(hwnd);
}

// ---------------------------------------------------------------- 窗口过程
static void onLButtonDown(HWND hwnd, int mx, int my) {
    if (getenv("EWN_LOG")) {
        FILE* lf = fopen("click.log", "a");
        if (lf) {
            int xr = (mx - BX) / CELL + 1, yr = (my - BY) / CELL + 1;
            fprintf(lf, "pid=%lu click client=(%d,%d) -> cell=(%d,%d) side=%d dice=%d sel=(%d,%d)\n",
                    (unsigned long)GetCurrentProcessId(), mx, my, xr, yr,
                    ui::g.side, ui::g.dice, ui::selX, ui::selY);
            fclose(lf);
        }
    }
    if (ui::replayMode) return;          // 复盘时禁止落子
    if (ui::g.winner >= 0) return;
    if (ui::g.side != ui::humanSide) return;
    if (mx < BX || my < BY) return;
    int x = (mx - BX) / CELL + 1;
    int y = (my - BY) / CELL + 1;
    if (x < 1 || x > 5 || y < 1 || y > 5) return;

    if (ui::selX == 0) {
        const bool mv = ui::g.movable(x, y, ui::humanSide, ui::g.dice);
        if (getenv("EWN_LOG")) {
            FILE* lf = fopen("click.log", "a");
            if (lf) { fprintf(lf, "  pick cell=(%d,%d) movable=%d\n", x, y, (int)mv); fclose(lf); }
        }
        if (mv) {
            ui::selX = x; ui::selY = y;
            ui::setStatus("已选中棋子，点绿色圆圈落子");
        } else {
            ui::setStatus("这枚棋子本回合不能动（骰子决定能动哪个编号）");
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }

    if (x == ui::selX && y == ui::selY) {
        ui::selX = ui::selY = 0;
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }

    int code = ui::g.check(ui::selX, ui::selY, x, y, ui::humanSide, ui::g.dice);
    if (getenv("EWN_LOG")) {
        FILE* lf = fopen("click.log", "a");
        if (lf) { fprintf(lf, "  try (%d,%d)->(%d,%d) code=%d\n", ui::selX, ui::selY, x, y, code); fclose(lf); }
    }
    if (code == 0) {
        afterMove(hwnd, ui::selX, ui::selY, x, y);
        return;
    }
    if (ui::g.movable(x, y, ui::humanSide, ui::g.dice)) {
        ui::selX = x; ui::selY = y;
        ui::setStatus("换选了另一枚棋子");
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }
    const char* msg = "走法不合法：只能沿前进方向走 1 格";
    if (code == 2) msg = "这枚棋子本回合不能动";
    if (code == 1) msg = "那里不是你的棋子";
    ui::setStatus(msg);
    InvalidateRect(hwnd, nullptr, FALSE);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE:
            ui::hwndMain = hwnd;
            CreateWindowExW(0, L"BUTTON", toW("新局").c_str(), WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                            PANEL_X + 6, BY + 5 * CELL - 150, 104, 34, hwnd, (HMENU)1001, nullptr, nullptr);
            CreateWindowExW(0, L"BUTTON", toW("保存").c_str(), WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                            PANEL_X + 6, BY + 5 * CELL - 108, 104, 34, hwnd, (HMENU)1002, nullptr, nullptr);
            CreateWindowExW(0, L"BUTTON", toW("读取").c_str(), WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                            PANEL_X + 6, BY + 5 * CELL - 66, 104, 34, hwnd, (HMENU)1003, nullptr, nullptr);
            ui::fontBig = CreateFontW(38, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                      OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                      DEFAULT_PITCH, L"Microsoft YaHei");
            ui::fontNum = CreateFontW(17, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                      OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                      DEFAULT_PITCH, L"Microsoft YaHei");
            ui::fontMid = CreateFontW(26, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                      OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                      DEFAULT_PITCH, L"Microsoft YaHei");
            return 0;

        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case 1001: doNew(hwnd); return 0;
                case 1002: doSave(hwnd); return 0;
                case 1003: doLoad(hwnd); return 0;
                case 1004:
                    MessageBoxW(hwnd, toW(
                        "爱恩斯坦棋（Einstein würfelt nicht）\n\n"
                        "· 骰子决定动哪一枚棋子：有同号棋子就动它，没有就动最接近的上下两号。\n"
                        "· 每次只能沿前进方向走 1 格（红方：右、下、右下；蓝方：左、上、左上）。\n"
                        "· 移动到有棋子的格子会把它吃掉，包括自己的棋子（吃子不分敌我）。\n"
                        "· 红方到达右下角 (x=5,y=5) 获胜；蓝方到达左上角 (x=1,y=1) 获胜。\n"
                        "· 吃掉对方全部棋子也获胜。\n\n"
                        "操作：点在金色光圈内的棋子选中，再点绿色圆圈落子。").c_str(),
                        toW("规则说明").c_str(), MB_OK | MB_ICONINFORMATION);
                    return 0;
                case 1005: DestroyWindow(hwnd); return 0;
                case 1006: enterReplay(hwnd); return 0;    // 复盘本局
                case 1007: {                                 // 打开复盘文件
                    wchar_t path[MAX_PATH];
                    if (!pickPath(false, path, MAX_PATH)) return 0;
                    const std::string u8 = U8(path);
                    const char* err = nullptr;
                    if (!loadReplay(u8.c_str(), &err)) {
                        ui::setStatus(std::string("读取失败：") + (err ? err : "未知错误"));
                        InvalidateRect(hwnd, nullptr, FALSE);
                        return 0;
                    }
                    enterReplay(hwnd);
                    return 0;
                }
                case 2001: case 2002: case 2003: case 2004: {
                    const int d = LOWORD(wp) - 2001;
                    ui::difficulty = d;
                    CheckMenuRadioItem(GetMenu(hwnd), 2001, 2004, 2001 + d, MF_BYCOMMAND);
                    char buf[112];
                    std::snprintf(buf, sizeof(buf), "难度已设为「%s」%s",
                                  ui::difficultyName(d),
                                  d >= 2 ? "（AI 用神经网络）" : "（AI 用手写评估）");
                    ui::setStatus(buf);
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
            }
            return 0;

        case WM_TIMER:
            if (wp == 1 && ui::pendingAI) {
                ui::pendingAI = false;
                KillTimer(hwnd, 1);
                doAIMove(hwnd);
            }
            return 0;

        case WM_LBUTTONDOWN:
            onLButtonDown(hwnd, (int)(short)LOWORD(lp), (int)(short)HIWORD(lp));
            return 0;

        case WM_KEYDOWN:
            if (ui::replayMode) {
                switch (wp) {
                    case VK_LEFT:  showReplayStep(ui::replayIdx - 1); InvalidateRect(hwnd, nullptr, FALSE); return 0;
                    case VK_RIGHT: showReplayStep(ui::replayIdx + 1); InvalidateRect(hwnd, nullptr, FALSE); return 0;
                    case VK_HOME:  showReplayStep(0); InvalidateRect(hwnd, nullptr, FALSE); return 0;
                    case VK_END:   showReplayStep((int)ui::history.size()); InvalidateRect(hwnd, nullptr, FALSE); return 0;
                    case VK_ESCAPE: exitReplay(hwnd); return 0;
                }
            }
            break;

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            HDC mem = CreateCompatibleDC(dc);
            HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
            HGDIOBJ old = SelectObject(mem, bmp);
            paint(mem, rc.right, rc.bottom);
            BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old);
            DeleteObject(bmp);
            DeleteDC(mem);
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_ERASEBKGND:
            return 1;

        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    // 必须用 W 版本：WM_SETTEXT 会交给它处理，A 版本会把 UTF-16 标题当 ANSI 解析 → 标题栏乱码
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int main() {
    {
        const char* rs = getenv("EWN_RANDSEED");
        srand(rs ? (unsigned)atoi(rs) : (unsigned)GetTickCount());
    }

    ui::netsOk = net::init() && net::init2();
    ui::setStatus(ui::netsOk ? "权重已加载，开始对局" : "权重加载失败，AI 退回贪心策略");

    WNDCLASSW wc;
    std::memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorA(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(28, 30, 38));
    wc.lpszClassName = L"EinsteinGUI";
    RegisterClassW(&wc);

    RECT wr{0, 0, ui::WIN_W, ui::WIN_H};
    AdjustWindowRect(&wr, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, TRUE);
    HWND hwnd = CreateWindowExW(0, L"EinsteinGUI", toW("爱恩斯坦棋 · 人机对弈").c_str(),
                                WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                                CW_USEDEFAULT, CW_USEDEFAULT,
                                wr.right - wr.left, wr.bottom - wr.top,
                                nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) return 1;

    if (getenv("EWN_LOG")) {   // 诊断：核对窗口标题的码点（排查编码类问题时用）
        std::wstring wt = toW("爱恩斯坦棋 · 人机对弈");
        wchar_t back[128] = {0};
        GetWindowTextW(hwnd, back, 127);
        FILE* lf = fopen("title.log", "a");
        if (lf) {
            fprintf(lf, "want:");
            for (wchar_t c : wt) fprintf(lf, " %04x", (unsigned)c);
            fprintf(lf, "\ngot :");
            for (int i = 0; back[i]; ++i) fprintf(lf, " %04x", (unsigned)back[i]);
            fprintf(lf, "\n");
            fclose(lf);
        }
    }

    HMENU menu = CreateMenu();
    HMENU gm = CreatePopupMenu();
    AppendMenuW(gm, MF_STRING, 1001, toW("新局(&N)\tCtrl+N").c_str());
    AppendMenuW(gm, MF_STRING, 1002, toW("保存(&S)\tCtrl+S").c_str());
    AppendMenuW(gm, MF_STRING, 1003, toW("读取(&O)\tCtrl+O").c_str());
    AppendMenuW(gm, MF_STRING, 1006, toW("复盘本局(&R)\tCtrl+R").c_str());
    AppendMenuW(gm, MF_STRING, 1007, toW("打开复盘(&P)").c_str());
    AppendMenuW(gm, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(gm, MF_STRING, 1005, toW("退出(&X)").c_str());
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)gm, toW("游戏(&G)").c_str());
    HMENU dm = CreatePopupMenu();
    AppendMenuW(dm, MF_STRING | (ui::difficulty == 0 ? MF_CHECKED : 0), 2001, toW("入门（最弱）").c_str());
    AppendMenuW(dm, MF_STRING | (ui::difficulty == 1 ? MF_CHECKED : 0), 2002, toW("简单").c_str());
    AppendMenuW(dm, MF_STRING | (ui::difficulty == 2 ? MF_CHECKED : 0), 2003, toW("困难（默认）").c_str());
    AppendMenuW(dm, MF_STRING | (ui::difficulty == 3 ? MF_CHECKED : 0), 2004, toW("专家（最强）").c_str());
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)dm, toW("难度(&D)").c_str());
    HMENU hm = CreatePopupMenu();
    AppendMenuW(hm, MF_STRING, 1004, toW("规则说明(&R)").c_str());
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)hm, toW("帮助(&H)").c_str());
    SetMenu(hwnd, menu);

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    doNew(hwnd);

    // 仅测试用：EWN_REPLAY_TEST=1 构造 3 步假对局 → 落盘 → 读回 → 逐字段对比，
    // 结果写进 replay_test.log（验证复盘文件的写读一致性）
    if (getenv("EWN_REPLAY_TEST")) {
        FILE* lg = fopen("replay_test.log", "w");
        // 构造 3 步：红1 右移、蓝1 左移、红2 右移（都走空格，无吃子）
        ui::replayInitial = ui::g;
        ui::history.clear();
        Game sim = ui::g;
        struct { int side, dice, x1, y1, x2, y2; } seq[3] = {
            {0, 3, 3, 1, 4, 1},
            {1, 1, 5, 3, 4, 3},
            {0, 6, 1, 3, 1, 4},
        };
        for (const auto& m : seq) {
            ui::ReplayStep s;
            s.captured = sim.grid[m.y2][m.x2];
            sim.move(m.x1, m.y1, m.x2, m.y2);
            s.side = m.side; s.dice = m.dice;
            s.x1 = m.x1; s.y1 = m.y1; s.x2 = m.x2; s.y2 = m.y2;
            std::memcpy(s.grid, sim.grid, sizeof(s.grid));
            ui::history.push_back(s);
        }
        CreateDirectoryW(L"replays", nullptr);
        const bool saved = saveReplayTo("replays\\_rt.txt");

        // 清空后读回
        ui::history.clear();
        ui::replayInitial.clear();
        const bool loaded = loadReplay("replays\\_rt.txt", nullptr);

        int fails = 0;
        auto check = [&](bool ok, const char* what) {
            if (!ok) { ++fails; if (lg) fprintf(lg, "FAIL: %s\n", what); }
        };
        check(saved, "save");
        check(loaded, "load");
        if ((int)ui::history.size() != 3) check(false, "step count");
        {
            // 从读回的初始局面按读回的走子逐步重放，对比每一步的快照
            Game rp = ui::replayInitial;
            for (int i = 0; i < 3 && i < (int)ui::history.size(); ++i) {
                const auto& s = ui::history[i];
                if (s.side != seq[i].side) check(false, "side");
                if (s.dice != seq[i].dice) check(false, "dice");
                if (s.x1 != seq[i].x1 || s.y1 != seq[i].y1 ||
                    s.x2 != seq[i].x2 || s.y2 != seq[i].y2) check(false, "move");
                if (s.captured != 0) check(false, "captured");
                rp.move(s.x1, s.y1, s.x2, s.y2);
                for (int y = 1; y <= 5; ++y)
                    for (int x = 1; x <= 5; ++x)
                        if (s.grid[y][x] != rp.grid[y][x]) check(false, "grid mismatch");
            }
            // 初始局面必须是标准开局（红1 左上、蓝6 右下）
            if (ui::replayInitial.grid[1][1] != 1 || ui::replayInitial.grid[5][5] != -6)
                check(false, "initial grid");
        }
        if (lg) {
            fprintf(lg, "fails=%d\n", fails);
            fclose(lg);
        }
        DestroyWindow(hwnd);
        return 0;   // 测试直接退出
    }

    // 仅测试用：EWN_TEST_WIN=0/1 把对局直接置为结束，用于检查结束横幅
    if (const char* tw = getenv("EWN_TEST_WIN")) {
        ui::g.winner = (atoi(tw) != 0) ? ui::aiSide : ui::humanSide;
        ui::g.rolled = false;
        ui::setStatus(ui::g.winner == ui::humanSide ? "你赢了！" : "AI 获胜 —— 再来一局？");
        InvalidateRect(hwnd, nullptr, TRUE);
    }

    MSG msg;
    while (GetMessageA(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && (GetKeyState(VK_CONTROL) & 0x8000)) {
            if (msg.wParam == 'N') { doNew(hwnd); continue; }
            if (msg.wParam == 'S') { doSave(hwnd); continue; }
            if (msg.wParam == 'O') { doLoad(hwnd); continue; }
            if (msg.wParam == 'R') { enterReplay(hwnd); continue; }
        }
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    return 0;
}
