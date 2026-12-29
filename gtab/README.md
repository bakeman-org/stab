# gtab

Generic tabbed X11 container for arbitrary commands, derived from `stab`.
Shell and TUI commands (`btop`, `$SHELL`, ...) run inside an embedded terminal
(default `st`, override with `-t`); X11 programs (`../original-st/st`,
`../stxlua/st`, ...) are launched directly and their top-level window is
reparented into the tabbed layout. Every `-c` command is executed via
`/bin/sh -c`, so shell commands and program paths both work.

## Build

```sh
./build.sh
```

Requires X11, Xft, and a terminal emulator supporting `-w <xid> -e`.

## Usage

```sh
gtab -c "btop" -c "htop" -c "cd ~/src && vim"
gtab -c "../original-st/st" -c "../stxlua/st"
gtab -g 1000x600+100+100 -t ~/.local/bin/st -c "btop"
```

With no `-c`, a single tab with `$SHELL` is opened.

Keys: `Ctrl+Tab` / `Ctrl+Shift+Tab` cycle tabs, `Ctrl+1..9` jump,
`Ctrl+Shift+Return` new shell tab, `Ctrl+Shift+W` close tab,
`Ctrl+Shift+Left/Right` move tab.
Mouse: click tab to focus, middle-click to close, wheel to cycle.
