#!/bin/sh
set -eu

cd "$(dirname "$0")"

# VERSION may contain any number of lines; escape each line into one C string.
{
	printf '#define VERSION "'
	sed 's/\\/\\\\/g; s/"/\\"/g' VERSION |
		awk 'NR > 1 { printf "\\n" } { printf "%s", $0 }'
	printf '"\n'
} >version.h

cc -O2 -Wall -Wextra -o gtab gtab.c \
	$(pkg-config --cflags --libs x11) \
	-I /usr/include/freetype2/ -lXft
