# EinsteinGame

爱恩斯坦棋（Einstein würfelt nicht!）人机对弈小游戏，Windows 图形界面版本。

## 功能

- 5×5 棋盘人机对弈（玩家执红先手，AI 执蓝）
- **四档难度**：入门 / 简单 / 困难（神经网络）/ 专家（3 层搜索）
- 陪练 AI：期望极大极小搜索（Expectimax）+ 卷积神经网络局面评估（双模型集成）
- 存档 / 读档（纯文本格式，带完整校验）
- 复盘对局：逐步回放本局或历史对局，对局结束自动落盘

## 运行

- 直接运行：双击 `EinsteinGUI.exe`（Windows，无需额外依赖，权重已内嵌）
- 从源码编译：

```
g++ -O2 -std=c++17 -mwindows -o EinsteinGUI.exe main.cpp -lcomdlg32 -lgdi32 -luser32
```

编译需要 MinGW-w64 的 g++，或直接运行 `源代码\build.bat`。

## 规则要点

- 掷骰子决定本回合能移动哪枚棋子（有同号动同号，否则动最近的上下号）
- 每次沿前进方向走 1 格（红：右/下/右下；蓝：左/上/左上）
- **吃子不分敌我**：移动到有棋子的格子就把它吃掉（包括自己的棋子）
- 先到达对角终点、或吃光对方棋子者获胜；无和棋

## 目录结构

```
EinsteinGUI.exe          可运行程序（权重内嵌，单文件）
作业报告.pdf / 答辩笔记.pdf / 说明.md   文档
源代码/
  main.cpp               Win32 图形界面 + 回合流程 + 难度 + 复盘
  game.h                 规则与存档
  build.bat              一键编译
  core/
    bot.cpp              AI 内核（Expectimax + 神经网络评估）
    net.h                网络前向（AVX2/SSE 向量化）
    weights.h / weights2.h   两套模型权重（base64 内嵌）
```

## 第三方库

无。仅依赖 Windows SDK 自带 Win32 API 与 C++ 标准库。
