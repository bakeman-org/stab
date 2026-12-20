set -xe

cc -O2 -Wall -Wextra -o stab stab.c $(pkg-config --cflags --libs x11) -I /usr/include/freetype2/ -lXft
