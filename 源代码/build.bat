@echo off
rem 编译爱恩斯坦棋 GUI（需要 MinGW g++ 在 PATH 里）
g++ -O2 -std=c++17 -mwindows -o EinsteinGUI.exe main.cpp -lcomdlg32 -lgdi32 -luser32
if errorlevel 1 (
  echo.
  echo 编译失败：请确认 g++ 可用
  pause
  exit /b 1
)
echo 编译完成：EinsteinGUI.exe
