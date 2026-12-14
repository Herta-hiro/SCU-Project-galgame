#!/bin/sh
# 编译脚本。在 Git Bash 或 MSYS2 bash 中执行: sh build.sh
set -e

case "$(gcc -dumpmachine)" in
  *mingw*) libs="-lraylib -lglfw3 -lopengl32 -lgdi32 -lwinmm -lpthread -static-libgcc" ;;
  *) libs="$(pkg-config --cflags --libs raylib) -pthread" ;;
esac

gcc -O2 -Wall -Wextra -std=c11 \
    -Isrc \
    src/main.c src/dpi.c src/script.c src/save.c src/ui.c src/util.c \
    src/menu.c src/ai.c src/response.c src/transport.c src/character.c src/chinese_font_data.c \
    -o gal.exe $libs

echo "built: gal.exe"
