#define _GNU_SOURCE
#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/Xft/Xft.h>
#include <X11/Xlib.h>
#include <X11/Xproto.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <locale.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <unistd.h>

#include "version.h"
#define MAX_TABS 9
#define LEN(a) (sizeof(a) / sizeof((a)[0]))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define CLEAN(m) ((m) & ~(numlock | LockMask))
#define MOD ControlMask

#define XEMBED_EMBEDDED_NOTIFY 0
#define XEMBED_FOCUS_IN 1
#define XEMBED_FOCUS_OUT 2

/* Gruber Darker palette, shared taste with stab */
static const char *fontname = "monospace:size=10";
static const char *col_border = "#453d41";
static const char *col_bar = "#101010";
static const char *col_tabfg = "#e4e4ef";
static const char *col_tabbg = "#282828";
static const char *col_selfg = "#181818";
static const char *col_selbg = "#ffdd33";
static const char *col_dim = "#95a99f";

typedef struct {
  Window win;
  pid_t pid;
  char cmd[256];
  bool mapped;
  bool direct;
  bool exited;
  int exit_code;
} Tab;

typedef struct {
  pid_t pid;
  int slot;
  bool direct;
} Pending;

static Display *dpy;
static int scr;
static Window root, win;
static int wx, wy, ww = 1000, wh = 700, rowh, bh;
static unsigned int numlock;
static XftFont *font;
static XftColor c_border, c_bar, c_tfg, c_tbg, c_sfg, c_sbg, c_dim;
static GC gc;
static Pixmap pm;
static Atom a_xembed, a_wmprotocols, a_wmdelete, a_netname, a_netpid;
static Tab *tabs[MAX_TABS];
static int ntabs, sel = -1;
static Pending pending[MAX_TABS];
static int npending;
static char term_path[PATH_MAX] = "st";
static char *cmds[MAX_TABS];
static int ncmds;
static Window kill_win = None;
static int kill_ticks;
static bool running = true;
static volatile sig_atomic_t got_sigchld;
static int (*xerrorxlib)(Display *, XErrorEvent *);

static void die(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  if (fmt[0] && fmt[strlen(fmt) - 1] == ':') {
    fputc(' ', stderr);
    perror(NULL);
  } else {
    fputc('\n', stderr);
  }
  exit(EXIT_FAILURE);
}

static void usage(void) {
  puts("gtab - generic tabbed X11 container (" VERSION ")");
  puts("usage: gtab [-g geometry] [-t terminal] [-c command]... [-v] [-h]");
  puts("  -c cmd    run a command in a new tab (repeatable, shell or program path)");
  puts("  -g geom   window geometry, e.g. 1000x600+100+100");
  puts("  -t path   terminal for TUI/shell commands (-w <xid> -e, default: st)");
  puts("            X11 programs are launched directly and reparented into a tab");
  puts("  -v        print version");
  puts("  -h        show this help");
  puts("keys: Ctrl+Tab / Ctrl+Shift+Tab cycle, Ctrl+1..9 jump,");
  puts("      Ctrl+Shift+Return new shell tab, Ctrl+Shift+W close tab");
  puts("mouse: click tab to focus, middle-click to close, wheel to cycle");
  puts("example: gtab -c \"btop\" -c \"htop\"");
  puts("         gtab -c \"../original-st/st\" -c \"../stxlua/st\"");
  puts("no -c: prints this help and exits (does not start a shell)");
}

static void *xmalloc(size_t n) {
  void *p = malloc(n);
  if (!p)
    die("gtab: malloc:");
  return p;
}

static XftColor color(const char *name) {
  XftColor c;
  if (!XftColorAllocName(dpy, DefaultVisual(dpy, scr),
                         DefaultColormap(dpy, scr), name, &c))
    die("gtab: cannot allocate color '%s'\n", name);
  return c;
}

static int textw(const char *s) {
  XGlyphInfo e;
  XftTextExtentsUtf8(dpy, font, (const FcChar8 *)s, (int)strlen(s), &e);
  return e.xOff;
}

static void updatenumlockmask(void) {
  XModifierKeymap *m = XGetModifierMapping(dpy);
  numlock = 0;
  for (int i = 0; i < 8; i++)
    for (int j = 0; j < m->max_keypermod; j++)
      if (m->modifiermap[i * m->max_keypermod + j] ==
          XKeysymToKeycode(dpy, XK_Num_Lock))
        numlock = (1 << i);
  XFreeModifiermap(m);
}

static long getpidprop(Window w) {
  Atom type;
  int format;
  unsigned long n, left;
  unsigned char *data = NULL;
  long pid = 0;
  if (XGetWindowProperty(dpy, w, a_netpid, 0, 1, False, XA_CARDINAL, &type,
                         &format, &n, &left, &data) == Success &&
      n >= 1 && format == 32 && data)
    pid = (long)*(unsigned long *)data;
  if (data)
    XFree(data);
  return pid;
}

static const char *const term_names[] = {
    "st",          "xterm",     "urxvt",     "alacritty", "kitty",
    "foot",        "konsole",   "wezterm",   "tilix",     "terminator",
    "xfce4-terminal", "gnome-terminal", "mate-terminal", "lxterminal",
};

static bool buf_has_x11(const char *buf, size_t n) {
  static const char *const needles[] = {
      "libX11.so", "libQt", "libgtk-", "libSDL", "libwayland-client",
      "libEGL.so"};
  for (size_t i = 0; i < LEN(needles); i++)
    if (memmem(buf, n, needles[i], strlen(needles[i])))
      return true;
  return false;
}

static bool line_has_term(const char *p, size_t n) {
  for (size_t i = 0; i < LEN(term_names); i++) {
    const char *name = term_names[i];
    size_t len = strlen(name);
    for (size_t j = 0; j + len <= n; j++) {
      if (memcmp(p + j, name, len))
        continue;
      bool left_ok = j == 0 || !isalnum((unsigned char)p[j - 1]);
      bool right_ok =
          j + len == n || !isalnum((unsigned char)p[j + len]);
      if (left_ok && right_ok)
        return true;
    }
  }
  return false;
}

/* Resolve the first executable word of a shell command via PATH. */
static const char *resolve_cmd(const char *cmd) {
  static char path[PATH_MAX];
  const char *p = cmd, *tok;
  size_t len;
  char *copy, *save, *dir;
  while (*p == ' ' || *p == '\t')
    p++;
  if (!strncmp(p, "exec ", 5))
    p += 5;
  while (*p == ' ' || *p == '\t')
    p++;
  for (;;) {
    const char *q = p;
    while (*q && (*q == '_' || isalnum((unsigned char)*q)))
      q++;
    if (*q == '=' && q > p) {
      while (*q && *q != ' ' && *q != '\t')
        q++;
      while (*q == ' ' || *q == '\t')
        q++;
      p = q;
    } else {
      break;
    }
  }
  tok = p;
  len = 0;
  while (tok[len] && !isspace((unsigned char)tok[len]) && tok[len] != ';' &&
         tok[len] != '|' && tok[len] != '&')
    len++;
  if (!len || len >= sizeof path)
    return NULL;
  if (memchr(tok, '/', len)) {
    memcpy(path, tok, len);
    path[len] = '\0';
    return path;
  }
  memcpy(path, tok, len);
  path[len] = '\0';
  copy = strdup(getenv("PATH") ? getenv("PATH") : "/usr/bin:/bin");
  if (!copy)
    return NULL;
  for (dir = strtok_r(copy, ":", &save); dir;
       dir = strtok_r(NULL, ":", &save)) {
    char cand[PATH_MAX * 2];
    int n = snprintf(cand, sizeof cand, "%s/%s", dir, path);
    if (n < 0 || (size_t)n >= sizeof cand)
      continue;
    if (!access(cand, X_OK)) {
      memcpy(path, cand, (size_t)n + 1);
      free(copy);
      return path;
    }
  }
  free(copy);
  return NULL;
}

/* An X11 program can be reparented into gtab; a TUI needs the embedded -t. */
static bool is_x11_command(const char *cmd) {
  const char *path = resolve_cmd(cmd);
  const char *base;
  char buf[65536];
  int fd;
  ssize_t n;
  if (!path)
    return false;
  base = strrchr(path, '/');
  base = base ? base + 1 : path;
  if (line_has_term(base, strlen(base)))
    return true;
  fd = open(path, O_RDONLY);
  if (fd < 0)
    return false;
  n = read(fd, buf, sizeof buf);
  close(fd);
  if (n <= 0)
    return false;
  if (buf_has_x11(buf, (size_t)n))
    return true;
  if (n >= 2 && buf[0] == '#' && buf[1] == '!') {
    const char *p = buf, *end = buf + n;
    while (p < end) {
      const char *nl = memchr(p, '\n', (size_t)(end - p));
      size_t l = nl ? (size_t)(nl - p) : (size_t)(end - p);
      if (line_has_term(p, l))
        return true;
      if (!nl)
        break;
      p = nl + 1;
    }
  }
  return false;
}

static void xsettitle(const char *str) {
  XTextProperty tp;
  if (XmbTextListToTextProperty(dpy, (char **)&str, 1, XUTF8StringStyle,
                                &tp) == Success) {
    XSetTextProperty(dpy, win, &tp, a_netname);
    XSetTextProperty(dpy, win, &tp, XA_WM_NAME);
    XFree(tp.value);
  }
}

static void xembed_message(Window w, long msg, long detail) {
  XEvent e;
  memset(&e, 0, sizeof e);
  e.xclient.type = ClientMessage;
  e.xclient.window = w;
  e.xclient.message_type = a_xembed;
  e.xclient.format = 32;
  e.xclient.data.l[0] = CurrentTime;
  e.xclient.data.l[1] = msg;
  e.xclient.data.l[2] = detail;
  e.xclient.data.l[3] = (long)win;
  XSendEvent(dpy, w, False, NoEventMask, &e);
}

static void drawtext(int x, int y, int w, int h, const char *s,
                     XftColor *fg, XftColor *bg, bool ellipsis) {
  char buf[320];
  const char *ell = "...";
  XftDraw *d;
  XRectangle r = {(short)x, (short)y, (unsigned short)w, (unsigned short)h};
  int len, avail = w - 10 - (ellipsis ? textw(ell) : 0);
  XSetForeground(dpy, gc, bg->pixel);
  XFillRectangles(dpy, pm, gc, &r, 1);
  if (!s || !*s || w <= 12)
    return;
  len = MIN((int)strlen(s), (int)sizeof buf - 4);
  while (len > 0) {
    char tmp[320];
    memcpy(tmp, s, len);
    tmp[len] = '\0';
    if (textw(tmp) <= avail)
      break;
    len--;
    while (len > 0 && (s[len] & 0xC0) == 0x80)
      len--;
  }
  if (len == 0)
    return;
  memcpy(buf, s, len);
  if (s[len] && ellipsis) {
    memcpy(buf + len, ell, 3);
    len += 3;
  }
  buf[len] = '\0';
  d = XftDrawCreate(dpy, pm, DefaultVisual(dpy, scr),
                    DefaultColormap(dpy, scr));
  XftDrawStringUtf8(d, fg, font, x + 5,
                    y + (h + font->ascent - font->descent) / 2,
                    (const FcChar8 *)buf, len);
  XftDrawDestroy(d);
}

static void draw_pane_status(void) {
  XftDraw *d;
  char msg[400];
  int w, x, y;
  if (sel < 0 || tabs[sel]->win != None)
    return;
  XSetForeground(dpy, gc, c_border.pixel);
  XFillRectangle(dpy, win, gc, 0, bh, ww, wh - bh);
  if (tabs[sel]->exited)
    snprintf(msg, sizeof msg, "%s  (exited: status %d)", tabs[sel]->cmd,
             tabs[sel]->exit_code);
  else
    snprintf(msg, sizeof msg, "%s  (waiting for window...)", tabs[sel]->cmd);
  w = textw(msg);
  x = (ww - w) / 2;
  if (x < 10)
    x = 10;
  y = bh + (wh - bh + font->ascent - font->descent) / 2;
  d = XftDrawCreate(dpy, win, DefaultVisual(dpy, scr),
                    DefaultColormap(dpy, scr));
  XftDrawStringUtf8(d, &c_dim, font, x, y, (const FcChar8 *)msg,
                    (int)strlen(msg));
  XftDrawDestroy(d);
}

static void drawbar(void) {
  char label[320], title[320];
  XSetForeground(dpy, gc, c_bar.pixel);
  XFillRectangle(dpy, pm, gc, 0, 0, ww, bh);
  if (ntabs == 0) {
    const char *hint = "gtab  |  gtab -c \"command\"";
    drawtext((ww - textw(hint)) / 2, 0, textw(hint) + 10, rowh, hint, &c_dim,
             &c_bar, false);
  } else {
    for (int i = 0; i < ntabs; i++) {
      int colx = (ww / ntabs) * i;
      int cw = (i == ntabs - 1) ? ww - colx : ww / ntabs;
      char cmd[256];
      snprintf(cmd, sizeof cmd, "%s", tabs[i]->cmd);
      for (char *p = cmd; *p; p++)
        if (*p == '\n' || *p == '\r')
          *p = ' ';
      if (tabs[i]->exited)
        snprintf(label, sizeof label, "[%d %s (exit %d)]", i + 1, cmd,
                 tabs[i]->exit_code);
      else
        snprintf(label, sizeof label, "[%d %s]", i + 1, cmd);
      drawtext(colx, 0, cw, rowh, label,
               i == sel ? &c_sfg : &c_tfg, i == sel ? &c_sbg : &c_tbg, true);
      if (i < ntabs - 1) {
        XSetForeground(dpy, gc, c_border.pixel);
        XFillRectangle(dpy, pm, gc, colx + cw - 1, 0, 1, rowh);
      }
    }
  }
  XSetForeground(dpy, gc, c_border.pixel);
  XFillRectangle(dpy, pm, gc, 0, rowh, ww, 1);
  if (sel >= 0) {
    snprintf(title, sizeof title, "gtab - %s", tabs[sel]->cmd);
    xsettitle(title);
  } else {
    xsettitle("gtab");
  }
  XCopyArea(dpy, pm, win, gc, 0, 0, ww, bh, 0, 0);
  draw_pane_status();
  XFlush(dpy);
}

static void place(Tab *t) {
  XConfigureEvent ce;
  if (!t || t->win == None || sel < 0)
    return;
  if (t != tabs[sel]) {
    if (t->mapped) {
      XUnmapWindow(dpy, t->win);
      t->mapped = false;
    }
    return;
  }
  if (ww < 1)
    ww = 1;
  if (wh - bh < 1)
    wh = bh + 1;
  XMoveResizeWindow(dpy, t->win, 0, bh, ww, wh - bh);
  memset(&ce, 0, sizeof ce);
  ce.type = ConfigureNotify;
  ce.display = dpy;
  ce.event = t->win;
  ce.window = t->win;
  ce.width = ww;
  ce.height = wh - bh;
  ce.border_width = 0;
  XSendEvent(dpy, t->win, False, StructureNotifyMask, (XEvent *)&ce);
  if (!t->mapped) {
    XMapWindow(dpy, t->win);
    t->mapped = true;
  }
  XRaiseWindow(dpy, t->win);
  xembed_message(t->win, XEMBED_FOCUS_IN, 0);
  XSetInputFocus(dpy, t->win, RevertToParent, CurrentTime);
}

static void focus(int i) {
  if (i < 0 || i >= ntabs || i == sel)
    return;
  if (sel >= 0 && tabs[sel]->win != None) {
    xembed_message(tabs[sel]->win, XEMBED_FOCUS_OUT, 0);
    if (tabs[sel]->mapped) {
      XUnmapWindow(dpy, tabs[sel]->win);
      tabs[sel]->mapped = false;
    }
  }
  sel = i;
  place(tabs[sel]);
  drawbar();
}

static void add_pending(pid_t pid, int slot, bool direct) {
  if (pid <= 0 || npending >= (int)LEN(pending))
    return;
  pending[npending].pid = pid;
  pending[npending].slot = slot;
  pending[npending].direct = direct;
  npending++;
}

/* Terminal commands (shell, TUI) are embedded via -t <term> -w <xid>. */
static void spawn_terminal(int i) {
  pid_t pid = fork();
  if (pid == 0) {
    char xid[32];
    close(ConnectionNumber(dpy));
    setsid();
    snprintf(xid, sizeof xid, "%lu", (unsigned long)win);
    execlp(term_path, term_path, "-w", xid, "-e", "/bin/sh", "-c",
           tabs[i]->cmd, (char *)NULL);
    fprintf(stderr, "gtab: exec %s:", term_path);
    _exit(127);
  }
  add_pending(pid, i, false);
}

/* X11 commands run directly; their top-level window is reparented into gtab. */
static void spawn_direct(int i) {
  pid_t pid = fork();
  if (pid == 0) {
    close(ConnectionNumber(dpy));
    setsid();
    execlp("/bin/sh", "sh", "-c", tabs[i]->cmd, (char *)NULL);
    fprintf(stderr, "gtab: exec /bin/sh:");
    _exit(127);
  }
  add_pending(pid, i, true);
}

static void newtab(const char *cmd) {
  Tab *t;
  if (ntabs >= MAX_TABS)
    return;
  t = xmalloc(sizeof *t);
  memset(t, 0, sizeof *t);
  t->win = None;
  t->direct = is_x11_command(cmd);
  snprintf(t->cmd, sizeof t->cmd, "%s", cmd);
  if (sel < 0)
    sel = ntabs;
  tabs[ntabs] = t;
  if (t->direct)
    spawn_direct(ntabs);
  else
    spawn_terminal(ntabs);
  ntabs++;
  drawbar();
}

static void kill_window(Window w) {
  XEvent ev;
  if (w == None)
    return;
  memset(&ev, 0, sizeof ev);
  ev.xclient.type = ClientMessage;
  ev.xclient.window = w;
  ev.xclient.message_type = a_wmprotocols;
  ev.xclient.format = 32;
  ev.xclient.data.l[0] = (long)a_wmdelete;
  ev.xclient.data.l[1] = CurrentTime;
  XSendEvent(dpy, w, False, NoEventMask, &ev);
  kill_win = w;
  kill_ticks = 3;
}

static void closetab(int i) {
  Tab *t;
  if (i < 0 || i >= ntabs)
    return;
  t = tabs[i];
  if (t->win != None) {
    XUnmapWindow(dpy, t->win);
    kill_window(t->win);
  }
  memmove(&tabs[i], &tabs[i + 1], (ntabs - i - 1) * sizeof *tabs);
  ntabs--;
  free(t);
  for (int j = 0; j < npending;) {
    if (pending[j].slot == i) {
      memmove(&pending[j], &pending[j + 1],
              (npending - j - 1) * sizeof pending[0]);
      npending--;
    } else {
      if (pending[j].slot > i)
        pending[j].slot--;
      j++;
    }
  }
  if (ntabs == 0) {
    sel = -1;
    running = false;
    drawbar();
    return;
  }
  /* left neighbour, matching stab's close semantics */
  sel = -1;
  focus(i > 0 ? i - 1 : 0);
  drawbar();
}

static void attach_window(Window w, int slot, long pid) {
  if (slot < 0 || slot >= ntabs || tabs[slot]->win != None)
    return;
  tabs[slot]->win = w;
  tabs[slot]->pid = pid;
  XSelectInput(dpy, w, PropertyChangeMask | StructureNotifyMask);
  xembed_message(w, XEMBED_EMBEDDED_NOTIFY, 0);
  place(tabs[slot]);
  drawbar();
}

static bool is_attached(Window w) {
  for (int i = 0; i < ntabs; i++)
    if (tabs[i]->win == w)
      return true;
  return false;
}

/* -w windows are children of gtab's window; only terminal pending slots match. */
static void manage(Window w) {
  if (is_attached(w))
    return;
  long pid = getpidprop(w);
  int idx = npending, slot;
  for (int i = 0; i < npending; i++)
    if (!pending[i].direct && pid > 0 && pending[i].pid == pid) {
      idx = i;
      break;
    }
  if (idx == npending)
    for (int i = 0; i < npending; i++)
      if (!pending[i].direct && tabs[pending[i].slot]->win == None) {
        idx = i;
        break;
      }
  if (idx == npending)
    return;
  slot = pending[idx].slot;
  memmove(&pending[idx], &pending[idx + 1],
          (npending - idx - 1) * sizeof pending[0]);
  npending--;
  attach_window(w, slot, pid);
}

static pid_t proc_ppid(pid_t pid) {
  char path[64], buf[512], state;
  FILE *f;
  char *rp;
  int ppid = 0;
  snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
  if (!(f = fopen(path, "r")))
    return 0;
  if (!fgets(buf, sizeof buf, f)) {
    fclose(f);
    return 0;
  }
  fclose(f);
  rp = strrchr(buf, ')');
  if (!rp || sscanf(rp + 2, "%c %d", &state, &ppid) != 2)
    return 0;
  return (pid_t)ppid;
}

static bool same_pgroup(pid_t pid, pid_t leader) {
  int depth;
  if (pid <= 0 || leader <= 0)
    return false;
  if (pid == leader || getpgid(pid) == leader)
    return true;
  for (depth = 0; depth < 8 && pid > 1; depth++) {
    pid = proc_ppid(pid);
    if (pid == leader)
      return true;
  }
  return false;
}

/* Top-level windows of directly spawned X11 commands, caught on root. */
static void direct_create(Window w, bool allow_order) {
  XClassHint ch = {0};
  bool has_class;
  long pid = getpidprop(w);
  int idx = npending, fallback = -1, slot;
  if (is_attached(w))
    return;
  for (int i = 0; i < npending; i++)
    if (pending[i].direct && same_pgroup((pid_t)pid, pending[i].pid)) {
      idx = i;
      break;
    }
  if (idx == npending && allow_order) {
    /* Clients without _NET_WM_PID (e.g. original st): match class or order. */
    has_class = XGetClassHint(dpy, w, &ch) == Success;
    for (int i = 0; i < npending; i++) {
      int s = pending[i].slot;
      if (!pending[i].direct || s < 0 || s >= ntabs)
        continue;
      if (fallback < 0 || s < pending[fallback].slot)
        fallback = i;
      if (idx == npending && has_class && ch.res_class &&
          !strcmp(ch.res_class, "st") &&
          line_has_term(tabs[s]->cmd, strlen(tabs[s]->cmd))) {
        idx = i;
      }
    }
    if (has_class) {
      if (ch.res_name)
        XFree(ch.res_name);
      if (ch.res_class)
        XFree(ch.res_class);
    }
    if (idx == npending)
      idx = fallback;
  }
  if (idx == npending)
    return;
  slot = pending[idx].slot;
  memmove(&pending[idx], &pending[idx + 1],
          (npending - idx - 1) * sizeof pending[0]);
  npending--;
  if (slot < 0 || slot >= ntabs || tabs[slot]->win != None)
    return;
  XReparentWindow(dpy, w, win, 0, bh);
  attach_window(w, slot, pid);
}

typedef struct {
  unsigned int mod;
  KeySym keysym;
} Key;

static const Key keys[] = {
    {MOD, XK_Tab},
    {MOD | ShiftMask, XK_Tab},
    {MOD | ShiftMask, XK_Return},
    {MOD | ShiftMask, XK_w},
    {MOD | ShiftMask, XK_Left},
    {MOD | ShiftMask, XK_Right},
    {MOD, XK_1},
    {MOD, XK_2},
    {MOD, XK_3},
    {MOD, XK_4},
    {MOD, XK_5},
    {MOD, XK_6},
    {MOD, XK_7},
    {MOD, XK_8},
    {MOD, XK_9},
};

static void grabkeys(void) {
  unsigned int mods[] = {0, LockMask, numlock, numlock | LockMask};
  for (size_t i = 0; i < LEN(keys); i++) {
    KeyCode kc = XKeysymToKeycode(dpy, keys[i].keysym);
    if (!kc)
      continue;
    for (size_t j = 0; j < LEN(mods); j++)
      XGrabKey(dpy, kc, keys[i].mod | mods[j], win, True, GrabModeAsync,
               GrabModeAsync);
  }
}

static void keypress(const XEvent *e) {
  const XKeyEvent *ev = &e->xkey;
  KeySym ks = XkbKeycodeToKeysym(dpy, ev->keycode, 0, 0);
  unsigned int st = CLEAN(ev->state);
  if (st == (MOD | ShiftMask)) {
    if (ks == XK_Tab) {
      if (ntabs > 0)
        focus((sel - 1 + ntabs) % ntabs);
      return;
    }
    if (ks == XK_Return) {
      const char *sh = getenv("SHELL");
      newtab(sh && *sh ? sh : "/bin/sh");
      return;
    }
    if (ks == XK_w) {
      if (sel >= 0)
        closetab(sel);
      return;
    }
    if (ks == XK_Left && sel >= 0) {
      int i = (sel - 1 + ntabs) % ntabs;
      Tab *t = tabs[sel];
      tabs[sel] = tabs[i];
      tabs[i] = t;
      sel = i;
      drawbar();
      return;
    }
    if (ks == XK_Right && sel >= 0) {
      int i = (sel + 1) % ntabs;
      Tab *t = tabs[sel];
      tabs[sel] = tabs[i];
      tabs[i] = t;
      sel = i;
      drawbar();
      return;
    }
  }
  if (st == MOD) {
    if (ks == XK_Tab) {
      if (ntabs > 0)
        focus((sel + 1) % ntabs);
      return;
    }
    if (ks >= XK_1 && ks <= XK_9 && (int)(ks - XK_1) < ntabs)
      focus((int)(ks - XK_1));
  }
}

static void buttonpress(const XEvent *e) {
  const XButtonPressedEvent *ev = &e->xbutton;
  int i;
  if (ev->window != win || ev->y > bh)
    return;
  if (ev->button == Button4 || ev->button == Button5) {
    if (ntabs > 0)
      focus(ev->button == Button4 ? (sel - 1 + ntabs) % ntabs
                                  : (sel + 1) % ntabs);
    return;
  }
  for (i = 0; i < ntabs; i++) {
    int colx = (ww / ntabs) * i;
    int cw = (i == ntabs - 1) ? ww - colx : ww / ntabs;
    if (ev->x >= colx && ev->x < colx + cw) {
      if (ev->button == Button1)
        focus(i);
      else if (ev->button == Button2)
        closetab(i);
      return;
    }
  }
}

static void clientmsg(const XEvent *e) {
  const XClientMessageEvent *ev = &e->xclient;
  if (ev->window == win && ev->message_type == a_wmprotocols &&
      ev->format == 32 && ev->data.l[0] == (long)a_wmdelete)
    running = false;
}

static void confignotify(const XEvent *e) {
  const XConfigureEvent *ev = &e->xconfigure;
  if (ev->window != win || (ev->width == ww && ev->height == wh))
    return;
  ww = ev->width;
  wh = ev->height;
  XFreePixmap(dpy, pm);
  pm = XCreatePixmap(dpy, root, ww, wh, DefaultDepth(dpy, scr));
  if (sel >= 0)
    place(tabs[sel]);
  drawbar();
}

/* Re-check root children for clients that set _NET_WM_PID after mapping. */
static void scan_direct(void) {
  Window r, p, *kids = NULL;
  unsigned int n = 0;
  if (!XQueryTree(dpy, root, &r, &p, &kids, &n))
    return;
  for (unsigned int i = 0; i < n; i++) {
    XWindowAttributes wa;
    if (is_attached(kids[i]) ||
        !XGetWindowAttributes(dpy, kids[i], &wa) || wa.override_redirect)
      continue;
    if (getpidprop(kids[i]) > 0)
      direct_create(kids[i], false);
  }
  if (kids)
    XFree(kids);
}

static void createnotify(const XEvent *e) {
  if (e->xcreatewindow.override_redirect)
    return;
  if (e->xcreatewindow.parent == root)
    direct_create(e->xcreatewindow.window, true);
  /* -w terminal windows are claimed on MapRequest, once _NET_WM_PID is set. */
}

static void maprequest(const XEvent *e) {
  Window w = e->xmaprequest.window;
  manage(w);
  for (int i = 0; i < ntabs; i++)
    if (tabs[i]->win == w)
      place(tabs[i]);
}

static void destroynotify(const XEvent *e) {
  for (int i = 0; i < ntabs; i++)
    if (tabs[i]->win == e->xdestroywindow.window) {
      closetab(i);
      return;
    }
}

static void expose(const XEvent *e);
static void (*handler[LASTEvent])(const XEvent *) = {
    [ButtonPress] = buttonpress,      [ClientMessage] = clientmsg,
    [ConfigureNotify] = confignotify, [CreateNotify] = createnotify,
    [DestroyNotify] = destroynotify,  [MapRequest] = maprequest,
    [KeyPress] = keypress,            [Expose] = expose,
};

static int xerror(Display *d, XErrorEvent *ee) {
  if (ee->error_code == BadWindow ||
      (ee->request_code == X_SetInputFocus && ee->error_code == BadMatch) ||
      (ee->request_code == X_ReparentWindow && ee->error_code == BadMatch) ||
      (ee->request_code == X_GrabKey && ee->error_code == BadAccess))
    return 0;
  fprintf(stderr, "gtab: xerror: request=%d error=%d\n", ee->request_code,
          ee->error_code);
  return xerrorxlib(d, ee);
}

static void sigchld_handler(int sig) {
  (void)sig;
  got_sigchld = 1;
}

static void note_exit_slot(int slot, int status) {
  int code;
  if (slot < 0 || slot >= ntabs || tabs[slot]->win != None)
    return;
  code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
  tabs[slot]->exited = true;
  tabs[slot]->exit_code = code;
  fprintf(stderr, "gtab: tab %d (%s) failed: exited with status %d\n", slot + 1,
          tabs[slot]->cmd, code);
  drawbar();
}

static void reap_children(void) {
  int status, i, slot;
  pid_t pid;
  if (!got_sigchld)
    return;
  got_sigchld = 0;
  while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
    slot = -1;
    for (i = 0; i < npending; i++)
      if (pending[i].pid == pid) {
        slot = pending[i].slot;
        memmove(&pending[i], &pending[i + 1],
                (npending - i - 1) * sizeof pending[0]);
        npending--;
        break;
      }
    if (slot >= 0) {
      note_exit_slot(slot, status);
      continue;
    }
    for (i = 0; i < ntabs; i++)
      if (tabs[i]->pid == pid && tabs[i]->win == None) {
        note_exit_slot(i, status);
        break;
      }
  }
}

static void expose(const XEvent *e) {
  (void)e;
  drawbar();
}

static void setup(const char *geometry) {
  struct sigaction sa;
  XClassHint ch;
  XSizeHints *sh;
  int bitm, tx = 0, ty = 0, tw = 0, th = 0;
  bool isfixed = false;
  if (!setlocale(LC_CTYPE, "") || !XSupportsLocale())
    fprintf(stderr, "gtab: no locale support\n");
  if (!(dpy = XOpenDisplay(NULL)))
    die("gtab: cannot open display");
  scr = DefaultScreen(dpy);
  root = RootWindow(dpy, scr);
  if (!(font = XftFontOpenName(dpy, scr, fontname)) &&
      !(font = XftFontOpenName(dpy, scr, "fixed")))
    die("gtab: cannot load font '%s'\n", fontname);
  rowh = font->ascent + font->descent + 8;
  bh = rowh + 1;
  c_border = color(col_border);
  c_bar = color(col_bar);
  c_tfg = color(col_tabfg);
  c_tbg = color(col_tabbg);
  c_sfg = color(col_selfg);
  c_sbg = color(col_selbg);
  c_dim = color(col_dim);
  a_xembed = XInternAtom(dpy, "_XEMBED", False);
  a_wmprotocols = XInternAtom(dpy, "WM_PROTOCOLS", False);
  a_wmdelete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
  a_netname = XInternAtom(dpy, "_NET_WM_NAME", False);
  a_netpid = XInternAtom(dpy, "_NET_WM_PID", False);
  updatenumlockmask();
  if (geometry) {
    bitm = XParseGeometry(geometry, &tx, &ty, (unsigned *)&tw, (unsigned *)&th);
    if (bitm & XValue)
      wx = tx;
    if (bitm & YValue)
      wy = ty;
    if (bitm & WidthValue)
      ww = tw;
    if (bitm & HeightValue)
      wh = th;
    if (bitm & XNegative)
      wx = DisplayWidth(dpy, scr) + wx - ww;
    if (bitm & YNegative)
      wy = DisplayHeight(dpy, scr) + wy - wh;
    if (bitm & (WidthValue | HeightValue))
      isfixed = true;
  }
  win = XCreateSimpleWindow(dpy, root, wx, wy, ww, wh, 0, c_border.pixel,
                            c_border.pixel);
  XMapRaised(dpy, win);
  XSelectInput(dpy, root, SubstructureNotifyMask);
  XSelectInput(dpy, win,
               SubstructureRedirectMask | SubstructureNotifyMask |
                   ButtonPressMask | ExposureMask | KeyPressMask |
                   StructureNotifyMask);
  grabkeys();
  ch.res_name = (char *)"gtab";
  ch.res_class = (char *)"Gtab";
  XSetClassHint(dpy, win, &ch);
  sh = XAllocSizeHints();
  if (isfixed) {
    sh->flags = PMaxSize | PMinSize;
    sh->min_width = sh->max_width = ww;
    sh->min_height = sh->max_height = wh;
  } else {
    sh->flags = PSize | PMinSize;
    sh->width = ww;
    sh->height = wh;
    sh->min_width = 200;
    sh->min_height = bh + 50;
  }
  XSetWMProperties(dpy, win, NULL, NULL, NULL, 0, sh, NULL, NULL);
  XFree(sh);
  XSetWMProtocols(dpy, win, &a_wmdelete, 1);
  xsettitle("gtab");
  long pid = (long)getpid();
  XChangeProperty(dpy, win, a_netpid, XA_CARDINAL, 32, PropModeReplace,
                  (unsigned char *)&pid, 1);
  xerrorxlib = XSetErrorHandler(xerror);
  pm = XCreatePixmap(dpy, root, ww, wh, DefaultDepth(dpy, scr));
  gc = XCreateGC(dpy, root, 0, NULL);
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_NOCLDSTOP | SA_RESTART;
  sa.sa_handler = sigchld_handler;
  sigaction(SIGCHLD, &sa, NULL);
}

static void cleanup(void) {
  for (int i = 0; i < ntabs; i++) {
    if (tabs[i]->win != None)
      XKillClient(dpy, tabs[i]->win);
    free(tabs[i]);
  }
  if (kill_win != None)
    XKillClient(dpy, kill_win);
  XSync(dpy, False);
  XFreePixmap(dpy, pm);
  XFreeGC(dpy, gc);
  XDestroyWindow(dpy, win);
  XCloseDisplay(dpy);
}

static void tick_kill(void) {
  XWindowAttributes wa;
  if (kill_win == None)
    return;
  if (!XGetWindowAttributes(dpy, kill_win, &wa)) {
    kill_win = None;
    return;
  }
  if (kill_ticks-- > 0)
    return;
  XKillClient(dpy, kill_win);
  kill_win = None;
}

int main(int argc, char **argv) {
  const char *geometry = NULL;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "-c") && i + 1 < argc) {
      if (ncmds < MAX_TABS)
        cmds[ncmds++] = argv[++i];
    } else if (!strcmp(argv[i], "-g") && i + 1 < argc)
      geometry = argv[++i];
    else if (!strcmp(argv[i], "-t") && i + 1 < argc) {
      strncpy(term_path, argv[++i], sizeof term_path - 1);
      term_path[sizeof term_path - 1] = '\0';
    } else if (!strcmp(argv[i], "-v")) {
      printf("gtab-%s\n", VERSION);
      return 0;
    } else if (!strcmp(argv[i], "-h")) {
      usage();
      return 0;
    } else
      die("usage: gtab [-g geometry] [-t terminal] [-c command]... [-v] [-h]\n");
  }
  if (ncmds == 0) {
    usage();
    return EXIT_SUCCESS;
  }
  for (int i = 0; i < ncmds; i++) {
    const char *p = cmds[i];
    while (*p == ' ' || *p == '\t')
      p++;
    if (!*p) {
      fprintf(stderr, "gtab: -c #%d: empty command\n", i + 1);
      return EXIT_FAILURE;
    }
  }
  setup(geometry);
  for (int i = 0; i < ncmds; i++)
    newtab(cmds[i]);
  while (running) {
    fd_set fds;
    struct timeval tv = {0, 100000};
    int xfd = ConnectionNumber(dpy);
    reap_children();
    while (XPending(dpy)) {
      XEvent ev;
      XNextEvent(dpy, &ev);
      if (handler[ev.type])
        handler[ev.type](&ev);
      if (!running)
        break;
    }
    if (!running)
      break;
    FD_ZERO(&fds);
    FD_SET(xfd, &fds);
    if (select(xfd + 1, &fds, NULL, NULL, &tv) == 0) {
      tick_kill();
      scan_direct();
    }
  }
  cleanup();
  return EXIT_SUCCESS;
}
