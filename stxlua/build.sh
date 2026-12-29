#!/bin/sh
set -eux

cd "$(dirname "$0")"

# VERSION may contain any number of lines; escape each line into one C string.
{
	printf '#define ST_VERSION "'
	sed 's/\\/\\\\/g; s/"/\\"/g' VERSION |
		awk 'NR > 1 { printf "\\n" } { printf "%s", $0 }'
	printf '"\n'
} >version.h

lua_pkg=lua5.4
pkg-config --exists "$lua_pkg" 2>/dev/null || lua_pkg=lua

cflags="-O2 -std=gnu2x -D_GNU_SOURCE -Wall ${CFLAGS:-}"
inc=$(pkg-config --cflags x11 xft xext harfbuzz fontconfig freetype2 "$lua_pkg")
libs=$(pkg-config --libs x11 xft xext harfbuzz fontconfig freetype2 "$lua_pkg")

${CC:-cc} $cflags $inc -o st st.c $libs -lm

if [ "${1:-}" = install ]; then
	install -Dm755 st "${DESTDIR}${PREFIX:-/usr/local}/bin/st"
	if [ -f st.info ]; then
		install -Dm644 st.info "${DESTDIR}${PREFIX:-/usr/local}/share/terminfo/s/st/st.info"
	fi
	exit 0
fi
