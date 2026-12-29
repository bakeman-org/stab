#define _POSIX_C_SOURCE 200809L
#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/Xft/Xft.h>
#include <X11/Xlib.h>
#include <X11/Xproto.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <errno.h>
#include <limits.h>
#include <linux/limits.h>
#include <locale.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define VERBOSE_KEYS 0

#define LEN(a) (sizeof(a) / sizeof((a)[0]))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) < (b) ? (b) : (a))
#define CLEAN(m) ((m) & ~(numlock | LockMask))
#include "version.h"

#define XEMBED_EMBEDDED_NOTIFY 0
#define XEMBED_FOCUS_IN 1
#define XEMBED_FOCUS_OUT 2

#define SPLIT_H 0 /* left | right */
#define SPLIT_V 1 /* top / bottom */

#define MAX_TABS 9   /* keep tab count under 10 (Ctrl+1..9) */
#define PANE_GAP 2   /* visible border between adjacent panes */
#define PANE_CHIP_W 36 /* width of one pane chip in the header */

/* Gruber Darker (tsoding / rexim Emacs theme) palette */
static const char *fontname = "monospace:size=10";
static const char *col_border = "#453d41"; /* pane separator / header bottom */
static const char *col_bar = "#101010";
static const char *col_tabfg = "#e4e4ef";
static const char *col_tabbg = "#282828";
static const char *col_selfg = "#181818";
static const char *col_selbg = "#ffdd33";
static const char *col_urgfg = "#181818";
static const char *col_urgbg = "#f43841";
static const char *col_dim = "#95a99f";
static const char *col_osd_bg = "#181818";
static const char *col_osd_fg = "#f4f4ff";

#define MOD ControlMask

typedef union {
  int i;
} Arg;

typedef struct {
  unsigned int mod;
  KeySym keysym;
  void (*func)(const Arg *);
  const Arg arg;
} Key;

typedef struct Node Node;
typedef struct Tab Tab;

typedef struct Client {
  Window win;
  pid_t pid;
  pid_t shell;
  char title[256];
  bool urgent;
  bool mapped;
  int zoom; /* per-st-instance zoom level */
  int x, y, w, h;
  Node *node;
  Tab *tab;
} Client;

typedef struct {
  Client **v;
  int n, cap;
} ClientList;

struct Node {
  bool split;
  int dir;
  double ratio;
  Node *a, *b;
  Client *c;
};

struct Tab {
  Node *root;
  Client *active;
  int tx, tw; /* tab column in the bar */
};

typedef struct {
  int tab;
  Client *c;
  int x, y, w, h; /* pane cell in the bar */
} PaneCell;

typedef struct {
  pid_t pid;
  Tab *tab;
  Node *node;
  int zoom;
} Pending;

typedef enum {
  CONF_NONE = 0,
  CONF_QUIT,
  CONF_CLOSE_PANE,
  CONF_CLOSE_TAB
} ConfirmKind;

static Display *dpy;
static int scr;
static Window root, win;
static int wx, wy, ww = 1000, wh = 700, rowh, bh;
static unsigned int numlock;
static XftFont *font;
static XftColor c_border, c_bar, c_tfg, c_tbg, c_sfg, c_sbg, c_urgfg, c_urgbg,
    c_dim, c_osd_bg, c_osd_fg;
static GC gc;
static Pixmap pm;
static Atom a_xembed, a_wmprotocols, a_wmdelete, a_netname, a_netstate,
    a_fullscreen, a_netpid;
static Tab **tabs;
static int ntabs, sel = -1;
static bool running = true;
static int (*xerrorxlib)(Display *, XErrorEvent *);
static Pending pending[64];
static size_t npending;
static char st_path[PATH_MAX] = "st";
static char last_cwd[PATH_MAX];
static char last_wmtitle[PATH_MAX + 16];
static PaneCell *cells;
static int ncells, capcells;

typedef enum { OSD_NONE, OSD_HELP, OSD_LEADER, OSD_NOTICE } OsdMode;

static OsdMode osd_mode = OSD_NONE;
static Window osd_win = None;
static XftFont *osd_font;
static bool osd_font_owned;
static float osd_font_scale;
static float osd_eff = 1.0f;
static float osd_scale = 1.0f;
static int osd_notice_ticks;
static char osd_notice_msg[160];

/* Confirmation dialog state */
static ConfirmKind confirm_kind = CONF_NONE;
static Window confirm_target = None;
static Tab *confirm_tab = NULL;
static Window confirm_win = None;
static bool confirm_kb_grabbed = false;

/* Split leader state: Ctrl+\ then an arrow key */
static bool split_leader = false;
static bool leader_kb_grabbed = false;

/* 强制关闭兜底：目标窗口不响应 WM_DELETE_WINDOW 时的超时销毁 */
#define KILL_WAIT_TICKS 3 /* 每个 tick 100ms */
static Window kill_pending_win = None;
static int kill_wait_ticks;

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
  printf("stab - 带标签页和分屏的 st 容器 (%s)\n", VERSION);
  puts("用法：");
  puts("  stab [选项]");
  puts("选项：");
  puts("  -g 几何尺寸    例如：800x500+100+100 或 -800x500（靠右）");
  puts("  -s 路径        指定 st 可执行文件路径，默认 st");
  puts("  -p 倍数        帮助面板缩放倍数，0.5~4.0，默认 1.0");
  puts("  -v             打印版本");
  puts("  -h             显示帮助文档");
  puts("快捷键：");
  puts("  Ctrl+Shift+Return   新建标签（最多 9 个），继承当前标签工作目录");
  puts("  Ctrl+Shift+W        关闭当前标签及其所有分屏（弹出确认）");
  puts("  Ctrl+Tab            正向顺序切换标签");
  puts("  Ctrl+Shift+Tab      反向顺序切换标签");
  puts("  Ctrl+Shift+Left     左移当前标签");
  puts("  Ctrl+Shift+Right    右移当前标签");
  puts("  Ctrl+1 ~ Ctrl+9     直接跳到第 1~9 号标签");
  puts("  Ctrl+\\ + 方向键     向左/右/上/下分屏（分屏前缀键，OSD 提示可用键）");
  puts("  Ctrl+Alt+方向键     聚焦对应方向的窗格");
  puts("  Ctrl+Shift+= / -    放大 / 缩小当前 st 实例字号及帮助面板");
  puts("  Ctrl+Shift+0        重置当前 st 实例字号及帮助面板缩放");
  puts("  Ctrl+Shift+/        弹出本帮助提示（OSD 面板）");
  puts("鼠标：");
  puts("  点击标签：切换标签；点击窗格内容或窗格按钮：聚焦该窗格");
  puts("  中键点击标签：关闭整个标签；中键点击窗格按钮：关闭该窗格（均弹出确认）");
  puts("  滚轮上下：顺序切换标签");
  puts("窗口标题固定以 stab 开头，居中标出当前工作目录（不省略为 ...）。");
  puts("关闭窗口（WM 关闭按钮 / WM_DELETE_WINDOW）会弹出确认对话框。");
  puts("对话框快捷键：y / Enter 确认，n / Esc 取消。");
}

static void *xmalloc(size_t n) {
  void *p;
  if (!(p = malloc(n)))
    die("stab: malloc:");
  return p;
}

static void *xrealloc(void *p, size_t n) {
  if (!(p = realloc(p, n)))
    die("stab: realloc:");
  return p;
}

static XftColor color(const char *name) {
  XftColor c;
  if (!XftColorAllocName(dpy, DefaultVisual(dpy, scr),
                         DefaultColormap(dpy, scr), name, &c))
    die("stab: cannot allocate color '%s'\n", name);
  return c;
}

static int textwn(const char *s, int n) {
  XGlyphInfo e;
  XftTextExtentsUtf8(dpy, font, (const FcChar8 *)s, n, &e);
  return e.xOff;
}

static int textw(const char *s) { return textwn(s, (int)strlen(s)); }

static int textwf(XftFont *f, const char *s) {
  XGlyphInfo e;
  XftTextExtentsUtf8(dpy, f, (const FcChar8 *)s, (int)strlen(s), &e);
  return e.xOff;
}

static void updatenumlockmask(void) {
  XModifierKeymap *modmap;
  int i, j;
  numlock = 0;
  modmap = XGetModifierMapping(dpy);
  for (i = 0; i < 8; i++)
    for (j = 0; j < modmap->max_keypermod; j++)
      if (modmap->modifiermap[i * modmap->max_keypermod + j] ==
          XKeysymToKeycode(dpy, XK_Num_Lock))
        numlock = (1 << i);
  XFreeModifiermap(modmap);
}

/* --- layout tree helpers -------------------------------------------- */

static Node *newnode(bool split) {
  Node *n = xmalloc(sizeof *n);
  memset(n, 0, sizeof *n);
  n->split = split;
  n->ratio = 0.5;
  return n;
}

static void freenode(Node *n) {
  if (!n)
    return;
  freenode(n->a);
  freenode(n->b);
  free(n);
}

static void freetab(Tab *t) {
  freenode(t->root);
  free(t);
}

static void clpush(ClientList *l, Client *c) {
  if (l->n >= l->cap) {
    l->cap = l->cap ? l->cap * 2 : 16;
    l->v = xrealloc(l->v, l->cap * sizeof *l->v);
  }
  l->v[l->n++] = c;
}

static void clcollect(Node *n, ClientList *l) {
  if (!n)
    return;
  if (!n->split) {
    if (n->c)
      clpush(l, n->c);
    return;
  }
  clcollect(n->a, l);
  clcollect(n->b, l);
}

static ClientList tabclients(Tab *t) {
  ClientList l = {NULL, 0, 0};
  if (t)
    clcollect(t->root, &l);
  return l;
}

static Client *firstclient(Node *n) {
  ClientList l = {NULL, 0, 0};
  Client *c;
  clcollect(n, &l);
  c = l.n > 0 ? l.v[0] : NULL;
  free(l.v);
  return c;
}

/* 找到指向 n 的槽位（&t->root 或父节点的 &a / &b），用于替换节点 */
static Node **nodeslot(Tab *t, Node *n) {
  Node *stack[128];
  int top = 0;
  if (!t || !n || !t->root)
    return NULL;
  if (t->root == n)
    return &t->root;
  stack[top++] = t->root;
  while (top > 0) {
    Node *cur = stack[--top];
    if (!cur->split)
      continue;
    if (cur->a == n)
      return &cur->a;
    if (cur->b == n)
      return &cur->b;
    if (cur->a && top < (int)LEN(stack))
      stack[top++] = cur->a;
    if (cur->b && top < (int)LEN(stack))
      stack[top++] = cur->b;
  }
  return NULL;
}

/* 找到叶子 n 所属的分裂节点，以及指向该分裂节点的槽位（在祖父或 t->root 中） */
static void findleafparent(Tab *t, Node *n, Node **parent, Node ***slot) {
  Node *stack[128];
  int top = 0;
  *parent = NULL;
  *slot = NULL;
  if (!t || !t->root || t->root == n)
    return;
  stack[top++] = t->root;
  while (top > 0) {
    Node *cur = stack[--top];
    if (!cur->split)
      continue;
    if (cur->a == n || cur->b == n) {
      *parent = cur;
      *slot = nodeslot(t, cur);
      return;
    }
    if (cur->a && top < (int)LEN(stack))
      stack[top++] = cur->a;
    if (cur->b && top < (int)LEN(stack))
      stack[top++] = cur->b;
  }
}

static Client *getclient(Window w) {
  int i;
  for (i = 0; i < ntabs; i++) {
    ClientList l = tabclients(tabs[i]);
    int j;
    for (j = 0; j < l.n; j++)
      if (l.v[j]->win == w) {
        Client *c = l.v[j];
        free(l.v);
        return c;
      }
    free(l.v);
  }
  return NULL;
}

static bool gettextprop(Window w, Atom atom, char *text, unsigned int size) {
  char **list = NULL;
  int n;
  XTextProperty name;
  if (!text || size == 0)
    return false;
  text[0] = '\0';
  XGetTextProperty(dpy, w, &name, atom);
  if (!name.nitems)
    return false;
  if (name.encoding == XA_STRING) {
    strncpy(text, (char *)name.value, size - 1);
  } else if (XmbTextPropertyToTextList(dpy, &name, &list, &n) >= Success &&
             n > 0 && *list) {
    strncpy(text, *list, size - 1);
    XFreeStringList(list);
  }
  text[size - 1] = '\0';
  XFree(name.value);
  return text[0] != '\0';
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

static void xsettitle(Window w, const char *str) {
  XTextProperty xtp;
  if (XmbTextListToTextProperty(dpy, (char **)&str, 1, XUTF8StringStyle,
                                &xtp) == Success) {
    XSetTextProperty(dpy, w, &xtp, a_netname);
    XSetTextProperty(dpy, w, &xtp, XA_WM_NAME);
    XFree(xtp.value);
  }
}

static bool protodel(Window w) {
  Atom *protocols;
  int i, n;
  bool ret = false;
  if (XGetWMProtocols(dpy, w, &protocols, &n)) {
    for (i = 0; i < n; i++)
      if (protocols[i] == a_wmdelete)
        ret = true;
    XFree(protocols);
  }
  return ret;
}

/* --- Confirmation dialog helpers ------------------------------------- */

static void drawbar(void);
static void osd_hide(void);
static void osd_show_leader(void);
static void remove_client(Client *c);
static void close_wholetab(Tab *t);
static Client *firstclient(Node *n);

static const char *confirm_msg(ConfirmKind kind) {
  if (kind == CONF_QUIT)
    return "Quit stab?  All tabs will be closed.";
  if (kind == CONF_CLOSE_TAB) {
    if (ntabs <= 1)
      return "Close last tab?  stab will exit.";
    return "Close this tab and all its panes?";
  }
  return "Close this pane?  The session will be terminated.";
}

static const char *confirm_hint(void) {
  return "y / Enter = confirm       n / Esc = cancel";
}

static void do_killtab_window(Window w) {
  XEvent ev;
  if (w == None)
    return;
  if (protodel(w)) {
    memset(&ev, 0, sizeof ev);
    ev.xclient.type = ClientMessage;
    ev.xclient.window = w;
    ev.xclient.message_type = a_wmprotocols;
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = (long)a_wmdelete;
    ev.xclient.data.l[1] = CurrentTime;
    XSendEvent(dpy, w, False, NoEventMask, &ev);
    /* 目标不理会 WM_DELETE_WINDOW（挂起、卡在退出流程）时窗格会一直留着，
       登记超时兜底，确认关闭的窗格最终一定消失 */
    kill_pending_win = w;
    kill_wait_ticks = KILL_WAIT_TICKS;
  } else {
    XKillClient(dpy, w);
  }
}

static void confirm_draw(void) {
  const char *msg, *hint;
  XftDraw *d;
  XWindowAttributes wa;
  int pad = 16, gap = 6, lh, w, h, y;

  if (confirm_win == None || confirm_kind == CONF_NONE)
    return;
  XGetWindowAttributes(dpy, confirm_win, &wa);
  w = wa.width;
  h = wa.height;
  msg = confirm_msg(confirm_kind);
  hint = confirm_hint();
  lh = font->ascent + font->descent + gap;

  XSetForeground(dpy, gc, c_osd_bg.pixel);
  XFillRectangle(dpy, confirm_win, gc, 0, 0, w, h);
  XSetForeground(dpy, gc, c_sbg.pixel);
  XSetLineAttributes(dpy, gc, 2, LineSolid, CapButt, JoinMiter);
  XDrawRectangle(dpy, confirm_win, gc, 1, 1, w - 3, h - 3);
  XSetLineAttributes(dpy, gc, 1, LineSolid, CapButt, JoinMiter);

  d = XftDrawCreate(dpy, confirm_win, DefaultVisual(dpy, scr),
                    DefaultColormap(dpy, scr));
  y = (h - lh * 2) / 2 + font->ascent;
  XftDrawStringUtf8(d, &c_osd_fg, font, pad, y, (const FcChar8 *)msg,
                    (int)strlen(msg));
  y += lh;
  XftDrawStringUtf8(d, &c_dim, font, pad, y, (const FcChar8 *)hint,
                    (int)strlen(hint));
  XftDrawDestroy(d);
  XFlush(dpy);
}

static void confirm_hide(void) {
  confirm_kind = CONF_NONE;
  confirm_target = None;
  confirm_tab = NULL;
  if (confirm_kb_grabbed) {
    XUngrabKeyboard(dpy, CurrentTime);
    confirm_kb_grabbed = false;
  }
  if (confirm_win != None) {
    XUnmapWindow(dpy, confirm_win);
    XFlush(dpy);
  }
}

static void confirm_resolve(bool ok) {
  ConfirmKind kind = confirm_kind;
  Window target = confirm_target;
  Tab *tab = confirm_tab;
  confirm_hide();
  /* 对话框 unmapped 后容器自身收不到绘制，主动重绘标签栏，清掉残留像素 */
  drawbar();
  if (!ok)
    return;
  if (kind == CONF_QUIT) {
    running = false;
  } else if (kind == CONF_CLOSE_TAB) {
    close_wholetab(tab);
  } else if (kind == CONF_CLOSE_PANE) {
    Client *c = getclient(target);
    /* 乐观关闭：先在本地摘掉窗格并让窗口让位，界面零延迟更新；
       结束 st 进程放到后面异步做，不再等它的 DestroyNotify */
    if (c)
      remove_client(c);
    if (target != None)
      XUnmapWindow(dpy, target);
    do_killtab_window(target);
  }
}

/* 键盘抓取：抓在容器窗口 win 上。容器永远 viewable，也不受"当前是第几个
   标签、对话框是否已经映射完成"影响；触发对话框的那次被动 grab 还没释放时
   首次抓取可能失败，所以重试几次，失败也不再静默。 */
static void confirm_grab(void) {
  struct timespec ts = {0, 1000000}; /* 1ms */
  int tries;
  if (confirm_kb_grabbed)
    return;
  for (tries = 0; tries < 5; tries++) {
    if (XGrabKeyboard(dpy, win, False, GrabModeAsync, GrabModeAsync,
                      CurrentTime) == GrabSuccess) {
      confirm_kb_grabbed = true;
      return;
    }
    XFlush(dpy);
    nanosleep(&ts, NULL);
  }
  fprintf(stderr, "stab: cannot grab keyboard for confirmation dialog\n");
}

static void leader_end(void);

static void confirm_show(ConfirmKind kind, Window target, Tab *tab) {
  const char *msg, *hint;
  XSetWindowAttributes swa;
  int pad = 16, gap = 6, lh, w, h, x, y, mw, hw;

  if (split_leader)
    leader_end();
  confirm_kind = kind;
  confirm_target = target;
  confirm_tab = tab;
  msg = confirm_msg(kind);
  hint = confirm_hint();
  lh = font->ascent + font->descent + gap;
  mw = textw(msg);
  hw = textw(hint);
  w = MAX(mw, hw) + pad * 2;
  h = lh * 2 + pad * 2;
  if (w > ww - 24)
    w = ww - 24;
  if (h > wh - bh - 16)
    h = wh - bh - 16;
  x = (ww - w) / 2;
  y = bh + (wh - bh - h) / 2;
  if (x < 8)
    x = 8;
  if (y < bh + 4)
    y = bh + 4;

  if (confirm_win == None) {
    memset(&swa, 0, sizeof swa);
    swa.override_redirect = True;
    swa.background_pixel = c_osd_bg.pixel;
    swa.event_mask = ExposureMask | KeyPressMask;
    confirm_win = XCreateWindow(dpy, win, x, y, w, h, 0, CopyFromParent,
                                InputOutput, CopyFromParent,
                                CWOverrideRedirect | CWBackPixel | CWEventMask,
                                &swa);
  } else {
    XMoveResizeWindow(dpy, confirm_win, x, y, w, h);
  }
  XMapRaised(dpy, confirm_win);
  XFlush(dpy);
  confirm_grab();
  confirm_draw();
  XRaiseWindow(dpy, confirm_win);
  XFlush(dpy);
}

static void request_closetab(Tab *t) {
  Client *active;
  if (!t || !t->root || confirm_kind != CONF_NONE)
    return;
  active = t->active ? t->active : firstclient(t->root);
  if (ntabs <= 1) {
    confirm_show(CONF_QUIT, None, NULL);
    return;
  }
  confirm_show(CONF_CLOSE_TAB, active ? active->win : None, t);
}

static void request_closepane(Client *c) {
  if (!c || confirm_kind != CONF_NONE)
    return;
  confirm_show(CONF_CLOSE_PANE, c->win, c->tab);
}

static void request_killtab(void) {
  if (sel < 0)
    return;
  request_closetab(tabs[sel]);
}

static void leader_end(void) {
  split_leader = false;
  if (leader_kb_grabbed) {
    XUngrabKeyboard(dpy, CurrentTime);
    leader_kb_grabbed = false;
  }
  if (osd_mode == OSD_LEADER)
    osd_hide();
  drawbar();
}

static void leader_begin(void) {
  struct timespec ts = {0, 1000000}; /* 1ms */
  int tries;
  if (sel < 0 || !tabs[sel]->active || confirm_kind != CONF_NONE)
    return;
  split_leader = true;
  for (tries = 0; tries < 5 && !leader_kb_grabbed; tries++) {
    if (XGrabKeyboard(dpy, win, False, GrabModeAsync, GrabModeAsync,
                      CurrentTime) == GrabSuccess)
      leader_kb_grabbed = true;
    else {
      XFlush(dpy);
      nanosleep(&ts, NULL);
    }
  }
  osd_show_leader();
  drawbar();
}

/* --- end confirmation dialog ---------------------------------------- */

static pid_t shellpid(Client *c) {
  char path[64], buf[256];
  FILE *f;
  if (c->shell)
    return c->shell;
  snprintf(path, sizeof path, "/proc/%d/task/%d/children", c->pid, c->pid);
  if (!(f = fopen(path, "r")))
    return 0;
  if (!fgets(buf, sizeof buf, f)) {
    fclose(f);
    return 0;
  }
  fclose(f);
  c->shell = (pid_t)strtol(buf, NULL, 10);
  return c->shell;
}

static bool tabdir(Client *c, char *buf, size_t n) {
  char path[64];
  pid_t sh;
  ssize_t r;
  if (!(sh = shellpid(c)))
    return false;
  snprintf(path, sizeof path, "/proc/%d/cwd", sh);
  r = readlink(path, buf, n - 1);
  if (r < 0)
    return false;
  buf[r] = '\0';
  return true;
}

static void setcontainerurgency(bool urg) {
  XWMHints *h = XGetWMHints(dpy, win);
  if (!h && !(h = XAllocWMHints()))
    return;
  if (urg)
    h->flags |= XUrgencyHint;
  else
    h->flags &= ~XUrgencyHint;
  XSetWMHints(dpy, win, h);
  XFree(h);
}

static void urg_accum(Client *c, void *ctx) {
  bool *urg = ctx;
  if (c->urgent)
    *urg = true;
}

static void recomputeurgency(void) {
  bool urg = false;
  int i;
  for (i = 0; i < ntabs; i++) {
    ClientList l = tabclients(tabs[i]);
    int j;
    for (j = 0; j < l.n; j++)
      urg_accum(l.v[j], &urg);
    free(l.v);
  }
  setcontainerurgency(urg);
}

static void drawtext(int x, int y, int w, int h, const char *s,
                     XftColor *fg, XftColor *bg, bool ellipsis) {
  char buf[640];
  const char *ell = "...";
  XftDraw *d;
  XRectangle r;
  int len, ty, avail;
  if (w <= 0 || h <= 0)
    return;
  r.x = (short)x;
  r.y = (short)y;
  r.width = (unsigned short)w;
  r.height = (unsigned short)h;
  XSetForeground(dpy, gc, bg->pixel);
  XFillRectangles(dpy, pm, gc, &r, 1);
  if (!s || !*s || w <= 12)
    return;
  len = (int)strlen(s);
  if (len > (int)sizeof buf - 4)
    len = (int)sizeof buf - 4;
  avail = w - 10 - (ellipsis ? textw(ell) : 0);
  while (len > 0 && textwn(s, len) > avail) {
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
  ty = y + (h + font->ascent - font->descent) / 2;
  d = XftDrawCreate(dpy, pm, DefaultVisual(dpy, scr),
                    DefaultColormap(dpy, scr));
  XftDrawStringUtf8(d, fg, font, x + 5, ty, (const FcChar8 *)buf, len);
  XftDrawDestroy(d);
}

static XftFont *osd_font_at(float s) {
  char name[96];
  if (osd_font && osd_font_scale == s)
    return osd_font;
  if (osd_font_owned && osd_font)
    XftFontClose(dpy, osd_font);
  osd_font = NULL;
  osd_font_owned = false;
  if (s == 1.0f) {
    osd_font = font;
  } else {
    snprintf(name, sizeof name, "%s:pixelsize=%d", fontname,
             (int)((font->ascent + font->descent) * s + 0.5f));
    osd_font = XftFontOpenName(dpy, scr, name);
    if (osd_font)
      osd_font_owned = true;
    else
      osd_font = font;
  }
  osd_font_scale = s;
  return osd_font;
}

/* OSD helper: both the full help panel and the emacs-style which-key panel
   for Ctrl+\ use the same window, so there is only one overlay at a time. */
static void osd_draw(const char *title, const char *const *keys,
                     const char *const *desc, int n) {
  XSetWindowAttributes swa;
  XftFont *f = NULL;
  XftDraw *d;
  float s;
  int i, k, x, y, w = 0, h = 0, lh = 0, maxw, pad = 0, gap = 0, keyw = 0,
      keygap = 0, rows;
  for (k = (int)(osd_scale * 10 + 0.5f); k >= 5; k--) {
    s = (float)k / 10.0f;
    f = osd_font_at(s);
    pad = (int)(12 * s + 0.5f);
    gap = (int)(4 * s + 0.5f);
    keygap = (int)(10 * s + 0.5f);
    lh = f->ascent + f->descent + gap;
    keyw = 0;
    if (keys)
      for (i = 0; i < n; i++)
        if (keys[i])
          keyw = MAX(keyw, textwf(f, keys[i]));
    maxw = title ? textwf(f, title) : 0;
    for (i = 0; i < n; i++) {
      int lw = textwf(f, desc[i]);
      if (keys && keys[i])
        lw += keyw + keygap;
      maxw = MAX(maxw, lw);
    }
    w = maxw + pad * 2;
    rows = n + (title ? 1 : 0);
    h = rows * lh + pad * 2;
    osd_eff = s;
    if ((w <= ww - 24 && h <= wh - bh - 16) || k == 5)
      break;
  }
  x = (ww - w) / 2;
  if (x < 12)
    x = 12;
  y = bh + 20;
  if (osd_win == None) {
    memset(&swa, 0, sizeof swa);
    swa.override_redirect = True;
    swa.background_pixel = c_osd_bg.pixel;
    swa.event_mask = ExposureMask;
    osd_win = XCreateWindow(
        dpy, win, x, y, w, h, 0, CopyFromParent, InputOutput, CopyFromParent,
        CWOverrideRedirect | CWBackPixel | CWEventMask, &swa);
  } else {
    XMoveResizeWindow(dpy, osd_win, x, y, w, h);
  }
  XMapRaised(dpy, osd_win);
  XSetForeground(dpy, gc, c_osd_bg.pixel);
  XFillRectangle(dpy, osd_win, gc, 0, 0, w, h);
  XSetForeground(dpy, gc, c_border.pixel);
  XDrawRectangle(dpy, osd_win, gc, 0, 0, w - 1, h - 1);
  d = XftDrawCreate(dpy, osd_win, DefaultVisual(dpy, scr),
                    DefaultColormap(dpy, scr));
  y = pad + f->ascent;
  if (title) {
    XftDrawStringUtf8(d, &c_osd_fg, f, pad, y, (const FcChar8 *)title,
                      (int)strlen(title));
    y += lh;
  }
  for (i = 0; i < n; i++) {
    if (keys && keys[i]) {
      int kw = keyw + keygap;
      XSetForeground(dpy, gc, c_sbg.pixel);
      XFillRectangle(dpy, osd_win, gc, pad, y - f->ascent, kw - gap,
                     lh - gap);
      XftDrawStringUtf8(d, &c_sfg, f, pad + gap / 2, y,
                        (const FcChar8 *)keys[i], (int)strlen(keys[i]));
      XftDrawStringUtf8(d, &c_osd_fg, f, pad + kw, y,
                        (const FcChar8 *)desc[i], (int)strlen(desc[i]));
    } else {
      XftDrawStringUtf8(d, &c_osd_fg, f, pad, y, (const FcChar8 *)desc[i],
                        (int)strlen(desc[i]));
    }
    y += lh;
  }
  XftDrawDestroy(d);
  XFlush(dpy);
}

static void osd_redraw(void) {
  static const char *help[] = {
      "Ctrl+Shift+Return    new tab (max 9)",
      "Ctrl+Shift+W         close tab (all its panes)",
      "Ctrl+Tab / Ctrl+Shift+Tab    cycle tabs",
      "Ctrl+Shift+Left/Right        move tab",
      "Ctrl+1..9            jump to tab",
      "Ctrl+\\ + Arrow       split left/right/up/down",
      "Ctrl+Alt+Arrow       focus neighbor pane",
      "Ctrl+Shift+= / -     zoom current st + panel",
      "Ctrl+Shift+0         reset current st zoom",
      "Ctrl+Shift+?         toggle this panel",
  };
  static const char *leader_keys[] = {"Left", "Right", "Up", "Down",
                                      "w",    "Tab",  "Esc"};
  static const char *leader_desc[] = {"split left", "split right", "split up",
                                      "split down", "close pane",  "next pane",
                                      "cancel"};
  char title[64];
  switch (osd_mode) {
  case OSD_HELP:
    osd_eff = osd_scale;
    snprintf(title, sizeof title, "stab help   x%.1f", osd_eff);
    osd_draw(title, NULL, help, (int)LEN(help));
    break;
  case OSD_LEADER:
    osd_draw("Ctrl+\\  which key?", leader_keys, leader_desc,
             (int)LEN(leader_keys));
    break;
  case OSD_NOTICE: {
    const char *msg = osd_notice_msg;
    osd_draw(NULL, NULL, &msg, 1);
    break;
  }
  default:
    osd_hide();
    break;
  }
}

static void osd_show_leader(void) {
  osd_mode = OSD_LEADER;
  osd_redraw();
}

static void osd_notice(const char *msg) {
  snprintf(osd_notice_msg, sizeof osd_notice_msg, "%s", msg);
  osd_mode = OSD_NOTICE;
  osd_notice_ticks = 20; /* 2s at 100ms per tick */
  osd_redraw();
}

static void osd_set_scale(float s) {
  if (s < 0.5f)
    s = 0.5f;
  if (s > 4.0f)
    s = 4.0f;
  if (s == osd_scale)
    return;
  osd_scale = s;
  if (osd_mode != OSD_NONE)
    osd_redraw();
}

static void osd_hide(void) {
  osd_mode = OSD_NONE;
  if (osd_win != None) {
    XUnmapWindow(dpy, osd_win);
    XFlush(dpy);
  }
}

static void compactcwd(char *buf, size_t n, const char *cwd) {
  const char *home = getenv("HOME");
  if (!cwd || !*cwd) {
    snprintf(buf, n, "stab");
    return;
  }
  if (home && *home && !strncmp(cwd, home, strlen(home)) &&
      (cwd[strlen(home)] == '/' || cwd[strlen(home)] == '\0'))
    snprintf(buf, n, "~%s", cwd + strlen(home));
  else
    snprintf(buf, n, "%s", cwd);
}

static void title_text(char *buf, size_t n, const char *cwd) {
  char compact[PATH_MAX];
  compactcwd(compact, sizeof compact, cwd);
  snprintf(buf, n, "stab  %s", compact);
}

static void cellpush(Client *c, int tab, int x, int y, int w, int h) {
  if (ncells >= capcells) {
    capcells = capcells ? capcells * 2 : 32;
    cells = xrealloc(cells, capcells * sizeof *cells);
  }
  cells[ncells].tab = tab;
  cells[ncells].c = c;
  cells[ncells].x = x;
  cells[ncells].y = y;
  cells[ncells].w = w;
  cells[ncells].h = h;
  ncells++;
}

/*
 * 单行紧凑标签栏：每个标签占一列，编号、当前目录和窗格按钮排在一起。
 *   [1 ~/onanism/stab][1.1][1.2]   [2 ~/src][2.1]
 * 窗格按钮和窗格内容区都可点击聚焦。
 */
static void drawbar(void) {
  char label[320], cwd[PATH_MAX], compact[256], title[PATH_MAX + 16],
      plab[64];
  int i, j, colx, cw, labelw, pane_total, pw, cx;
  ncells = 0;
  XSetForeground(dpy, gc, c_bar.pixel);
  XFillRectangle(dpy, pm, gc, 0, 0, ww, bh);
  if (ntabs == 0) {
    const char *hint = "stab  |  Ctrl+Shift+Return: new tab";
    int tw = textw(hint);
    drawtext((ww - tw) / 2, 0, tw + 10, rowh, hint, &c_dim, &c_bar, false);
    goto commit;
  }
  for (i = 0; i < ntabs; i++) {
    Client *active = tabs[i]->active;
    ClientList l;
    XftColor *fg = &c_tfg, *bg = &c_tbg;
    colx = (ww / ntabs) * i;
    cw = (i == ntabs - 1) ? ww - colx : ww / ntabs;
    tabs[i]->tx = colx;
    tabs[i]->tw = cw;
    if (!active) {
      l = tabclients(tabs[i]);
      active = l.n > 0 ? l.v[0] : NULL;
      free(l.v);
    }
    if (i == sel) {
      fg = &c_sfg;
      bg = &c_sbg;
    } else if (active && active->urgent) {
      fg = &c_urgfg;
      bg = &c_urgbg;
    }
    l = tabclients(tabs[i]);
    /* 多窗格时在标签列右侧放紧凑窗格按钮，单窗格时整列即该窗格 */
    pane_total = 0;
    if (l.n > 1) {
      pane_total = MIN(l.n * PANE_CHIP_W, cw / 2);
      if (pane_total / l.n < 18 || cw - pane_total < 80)
        pane_total = 0;
    }
    labelw = cw - pane_total;
    cwd[0] = '\0';
    if (active)
      tabdir(active, cwd, sizeof cwd);
    compactcwd(compact, sizeof compact,
               cwd[0] ? cwd : (i == sel ? last_cwd : ""));
    snprintf(label, sizeof label, "[%d %s]", i + 1,
             compact[0] ? compact : (active ? active->title : "st"));
    drawtext(colx, 0, labelw, rowh, label, fg, bg, true);
    for (j = 0; j < l.n && pane_total > 0; j++) {
      Client *c = l.v[j];
      XftColor *pfg = &c_dim, *pbg = &c_tbg;
      cx = colx + labelw + (pane_total / l.n) * j;
      pw = (j == l.n - 1) ? colx + cw - cx : pane_total / l.n;
      if (c == tabs[i]->active) {
        pfg = &c_sfg;
        pbg = &c_sbg;
      } else if (c->urgent) {
        pfg = &c_urgfg;
        pbg = &c_urgbg;
      }
      snprintf(plab, sizeof plab, "%d%c", j + 1,
               c->zoom > 0 ? '+' : (c->zoom < 0 ? '-' : ' '));
      drawtext(cx, 0, pw, rowh, plab, pfg, pbg, false);
      cellpush(c, i, cx, 0, pw, rowh);
    }
    free(l.v);
    if (i < ntabs - 1) {
      XSetForeground(dpy, gc, c_border.pixel);
      XFillRectangle(dpy, pm, gc, colx + cw - 1, 0, 1, rowh);
    }
  }
  /* 标签栏底边细线 */
  XSetForeground(dpy, gc, c_border.pixel);
  XFillRectangle(dpy, pm, gc, 0, rowh, ww, 1);

  /* 容器标题：固定 stab 开头 + 当前工作目录 */
  cwd[0] = '\0';
  if (sel >= 0 && tabs[sel]->active &&
      tabdir(tabs[sel]->active, cwd, sizeof cwd))
    snprintf(last_cwd, sizeof last_cwd, "%s", cwd);
  title_text(title, sizeof title, cwd[0] ? cwd : last_cwd);
  if (strcmp(title, last_wmtitle)) {
    xsettitle(win, title);
    snprintf(last_wmtitle, sizeof last_wmtitle, "%s", title);
  }
commit:
  /* 只回贴标签栏那一条：整窗拷贝等于每次刷新都把整个窗口像素搬一遍 */
  XCopyArea(dpy, pm, win, gc, 0, 0, ww, bh, 0, 0);
  XFlush(dpy);
}

/* --- pane layout ----------------------------------------------------- */

static void xembed_message(Window w, long msg, long detail) {
  XEvent e;
  if (w == None)
    return;
  memset(&e, 0, sizeof e);
  e.xclient.type = ClientMessage;
  e.xclient.window = w;
  e.xclient.message_type = a_xembed;
  e.xclient.format = 32;
  e.xclient.data.l[0] = CurrentTime;
  e.xclient.data.l[1] = msg;
  e.xclient.data.l[2] = detail;
  e.xclient.data.l[3] = (long)win;
  e.xclient.data.l[4] = 0;
  XSendEvent(dpy, w, False, NoEventMask, &e);
}

static void xembed_notify(Window w) { xembed_message(w, XEMBED_EMBEDDED_NOTIFY, 0); }

static void place_client(Client *c, int x, int y, int w, int h,
                         bool visible) {
  XConfigureEvent ce;
  if (!visible) {
    if (c->mapped) {
      XUnmapWindow(dpy, c->win);
      c->mapped = false;
    }
    return;
  }
  if (w < 1)
    w = 1;
  if (h < 1)
    h = 1;
  if (c->mapped && c->x == x && c->y == y && c->w == w && c->h == h)
    return;
  c->x = x;
  c->y = y;
  c->w = w;
  c->h = h;
  XMoveResizeWindow(dpy, c->win, x, y, w, h);
  memset(&ce, 0, sizeof ce);
  ce.type = ConfigureNotify;
  ce.display = dpy;
  ce.event = c->win;
  ce.window = c->win;
  ce.x = x;
  ce.y = y;
  ce.width = w;
  ce.height = h;
  ce.border_width = 0;
  ce.above = None;
  ce.override_redirect = False;
  XSendEvent(dpy, c->win, False, StructureNotifyMask, (XEvent *)&ce);
  if (!c->mapped) {
    XMapWindow(dpy, c->win);
    c->mapped = true;
  }
}

static void layout_node(Node *n, int x, int y, int w, int h, bool visible) {
  int aw, ah, half = PANE_GAP / 2;
  if (!n)
    return;
  if (!n->split) {
    if (n->c)
      place_client(n->c, x, y, w, h, visible);
    return;
  }
  if (n->dir == SPLIT_H) {
    aw = (int)(w * n->ratio);
    if (aw < half + 1)
      aw = half + 1;
    if (aw > w - half - 1)
      aw = w - half - 1;
    if (aw < 1)
      aw = 1;
    layout_node(n->a, x, y, MAX(1, aw - half), h, visible);
    layout_node(n->b, x + aw + half, y, MAX(1, w - aw - half), h, visible);
  } else {
    ah = (int)(h * n->ratio);
    if (ah < half + 1)
      ah = half + 1;
    if (ah > h - half - 1)
      ah = h - half - 1;
    if (ah < 1)
      ah = 1;
    layout_node(n->a, x, y, w, MAX(1, ah - half), visible);
    layout_node(n->b, x, y + ah + half, w, MAX(1, h - ah - half), visible);
  }
}

static void layout_apply(Tab *t) {
  if (!t)
    return;
  layout_node(t->root, 0, bh, ww, wh - bh, t == tabs[sel]);
  /* 容器背景即分隔线颜色：重画窗格间隙，上下分屏也有可见边线 */
  XClearArea(dpy, win, 0, bh, ww, wh - bh, False);
}

static void layout_hide(Tab *t) {
  if (t)
    layout_node(t->root, 0, bh, ww, wh - bh, false);
}

/* --- stab-controlled zoom (stxlua: alt+=/-/0; original st: Ctrl+Shift+PgUp/PgDn/Home) --- */

static bool is_original_st(Window w) {
  XClassHint ch = {0};
  bool orig = false;
  if (XGetClassHint(dpy, w, &ch) == Success) {
    if (ch.res_class && strcmp(ch.res_class, "st"))
      orig = true;
    if (ch.res_name)
      XFree(ch.res_name);
    if (ch.res_class)
      XFree(ch.res_class);
  }
  return orig;
}

static void send_zoom_key(Window w, int kind) {
  XEvent ev;
  KeySym ks;
  KeyCode kc;
  unsigned int state;
  if (w == None)
    return;
  if (is_original_st(w)) {
    state = ControlMask | ShiftMask;
    if (kind == 0)
      ks = XK_Home; /* zoomreset */
    else if (kind > 0)
      ks = XK_Prior; /* zoom +1 */
    else
      ks = XK_Next; /* zoom -1 */
  } else {
    state = Mod1Mask;
    if (kind == 0)
      ks = XK_0; /* zoom_reset */
    else if (kind > 0)
      ks = XK_equal; /* zoom +1 */
    else
      ks = XK_minus; /* zoom -1 */
  }
  kc = XKeysymToKeycode(dpy, ks);
  if (!kc)
    return;
  memset(&ev, 0, sizeof ev);
  ev.xkey.type = KeyPress;
  ev.xkey.display = dpy;
  ev.xkey.window = w;
  ev.xkey.root = root;
  ev.xkey.time = CurrentTime;
  ev.xkey.state = state;
  ev.xkey.keycode = kc;
  ev.xkey.same_screen = True;
  XSendEvent(dpy, w, False, KeyPressMask, &ev);
  ev.xkey.type = KeyRelease;
  XSendEvent(dpy, w, False, KeyReleaseMask, &ev);
  XFlush(dpy);
}

/* 只缩放当前 st 实例，不影响同一标签或其它标签里的其它 st */
static void client_zoom(Client *c, int delta) {
  int nz;
  if (!c)
    return;
  nz = delta == 0 ? 0 : MAX(-5, MIN(10, c->zoom + delta));
  if (nz == c->zoom && delta != 0)
    return;
  c->zoom = nz;
  send_zoom_key(c->win, delta);
  drawbar();
}

static void apply_pane_zoom(Client *c) {
  int i, steps;
  if (!c || c->zoom == 0)
    return;
  steps = c->zoom > 0 ? c->zoom : -c->zoom;
  for (i = 0; i < steps; i++)
    send_zoom_key(c->win, c->zoom > 0 ? 1 : -1);
}

/* --- focus / tabs / splits ------------------------------------------ */

static void focus(Client *c) {
  int ti, i;
  Client *prev;
  XWMHints *h;
  if (!c)
    return;
  for (ti = 0; ti < ntabs; ti++)
    if (tabs[ti] == c->tab)
      break;
  if (ti >= ntabs)
    return;
  if (ti != sel) {
    if (sel >= 0)
      layout_hide(tabs[sel]);
    sel = ti;
  }
  prev = c->tab->active;
  c->tab->active = c;
  if (prev && prev != c)
    xembed_message(prev->win, XEMBED_FOCUS_OUT, 0);
  layout_apply(c->tab);
  XRaiseWindow(dpy, c->win);
  xembed_message(c->win, XEMBED_FOCUS_IN, 0);
  XSetInputFocus(dpy, c->win, RevertToParent, CurrentTime);
  if (c->urgent) {
    c->urgent = false;
    if ((h = XGetWMHints(dpy, c->win))) {
      h->flags &= ~XUrgencyHint;
      XSetWMHints(dpy, c->win, h);
      XFree(h);
    }
    recomputeurgency();
  }
  if (osd_mode != OSD_NONE && osd_win != None)
    XRaiseWindow(dpy, osd_win);
  if (confirm_win != None && confirm_kind != CONF_NONE)
    XRaiseWindow(dpy, confirm_win);
  i = 0;
  (void)i;
  drawbar();
}

static void focus_tab(int i) {
  ClientList l;
  Client *c;
  if (i < 0 || i >= ntabs || !tabs[i]->root)
    return;
  c = tabs[i]->active;
  if (!c || getclient(c->win) != c) {
    l = tabclients(tabs[i]);
    c = l.n > 0 ? l.v[0] : NULL;
    free(l.v);
  }
  focus(c);
}

static void spawn_st(Tab *t, Node *node, const char *dir, int zoom) {
  pid_t pid;
  if (npending >= LEN(pending))
    return;
  pid = fork();
  if (pid == 0) {
    char xid[32];
    close(ConnectionNumber(dpy));
    setsid();
    if (dir)
      chdir(dir);
    snprintf(xid, sizeof xid, "%lu", (unsigned long)win);
    execlp(st_path, st_path, "-w", xid, (char *)NULL);
    fprintf(stderr, "stab: exec st:");
    _exit(127);
  }
  if (pid > 0) {
    pending[npending].pid = pid;
    pending[npending].tab = t;
    pending[npending].node = node;
    pending[npending].zoom = zoom;
    npending++;
  }
}

static void newtab(void) {
  char cwd[PATH_MAX];
  const char *dir = NULL;
  Tab *t;
  int pos, zoom = 0;
  if (ntabs >= MAX_TABS) {
    char msg[80];
    snprintf(msg, sizeof msg, "maximum %d tabs reached", MAX_TABS);
    osd_notice(msg);
    return;
  }
  if (sel >= 0 && tabs[sel]->active) {
    if (tabdir(tabs[sel]->active, cwd, sizeof cwd))
      dir = cwd;
    zoom = tabs[sel]->active->zoom;
  }
  t = xmalloc(sizeof *t);
  memset(t, 0, sizeof *t);
  t->root = newnode(false);
  pos = sel >= 0 ? MIN(sel + 1, ntabs) : ntabs;
  tabs = xrealloc(tabs, (ntabs + 1) * sizeof *tabs);
  if (pos < ntabs)
    memmove(&tabs[pos + 1], &tabs[pos], (ntabs - pos) * sizeof *tabs);
  tabs[pos] = t;
  ntabs++;
  spawn_st(t, t->root, dir, zoom);
}

/* dir: 0=left, 1=right, 2=up, 3=down */
static void split_pane(int dir) {
  Client *c;
  Tab *t;
  Node *leaf, **slot, *split, *fresh;
  char cwd[PATH_MAX];
  const char *wd = NULL;
  int orient = (dir == 0 || dir == 1) ? SPLIT_H : SPLIT_V;

  if (sel < 0 || !(c = tabs[sel]->active))
    return;
  t = c->tab;
  leaf = c->node;
  if (!leaf)
    return;
  if (orient == SPLIT_H && c->w > 0 && c->w < 160)
    return;
  if (orient == SPLIT_V && c->h > 0 && c->h < 120)
    return;
  if (npending >= LEN(pending))
    return;
  if (tabdir(c, cwd, sizeof cwd))
    wd = cwd;

  split = newnode(true);
  split->dir = orient;
  fresh = newnode(false);
  if (dir == 0 || dir == 2) {
    /* 新窗格在左/上，当前窗格在右/下 */
    split->a = fresh;
    split->b = leaf;
  } else {
    /* 新窗格在右/下，当前窗格在左/上 */
    split->a = leaf;
    split->b = fresh;
  }
  slot = nodeslot(t, leaf);
  if (!slot) {
    freenode(split);
    return;
  }
  *slot = split;
  spawn_st(t, fresh, wd, c->zoom);
  layout_apply(t);
  drawbar();
}

static void pane_neighbor(Tab *t, Client *c, int dir) {
  ClientList l;
  Client *best = NULL;
  int bestdist = INT_MAX, i, cx, cy;
  if (!t || !c)
    return;
  l = tabclients(t);
  cx = c->x + c->w / 2;
  cy = c->y + c->h / 2;
  for (i = 0; i < l.n; i++) {
    Client *o = l.v[i];
    int ox = o->x + o->w / 2, oy = o->y + o->h / 2;
    int primary, cross, dist;
    if (o == c)
      continue;
    if (dir == 0)
      primary = cx - ox, cross = MIN(c->y + c->h, o->y + o->h) -
                                 MAX(c->y, o->y);
    else if (dir == 1)
      primary = ox - cx, cross = MIN(c->y + c->h, o->y + o->h) -
                                 MAX(c->y, o->y);
    else if (dir == 2)
      primary = cy - oy, cross = MIN(c->x + c->w, o->x + o->w) -
                                 MAX(c->x, o->x);
    else
      primary = oy - cy, cross = MIN(c->x + c->w, o->x + o->w) -
                                 MAX(c->x, o->x);
    if (primary <= 0 || cross <= 0)
      continue;
    dist = primary + (cross < 40 ? 1000 - cross : 0);
    if (dist < bestdist) {
      bestdist = dist;
      best = o;
    }
  }
  free(l.v);
  if (best)
    focus(best);
}

static void cycle_panes(void) {
  ClientList l;
  int i;
  Client *next;
  if (sel < 0)
    return;
  l = tabclients(tabs[sel]);
  if (l.n <= 1) {
    free(l.v);
    return;
  }
  for (i = 0; i < l.n; i++)
    if (l.v[i] == tabs[sel]->active)
      break;
  next = l.v[(i + 1) % l.n];
  free(l.v);
  focus(next);
}

static void cycle_tab(const Arg *arg) {
  if (ntabs == 0)
    return;
  if (arg->i > 0)
    focus_tab((sel + 1) % ntabs);
  else
    focus_tab((sel - 1 + ntabs) % ntabs);
}

static void movetab(const Arg *arg) {
  Tab *t;
  int i;
  if (sel < 0)
    return;
  i = (sel + arg->i + ntabs) % ntabs;
  if (i == sel)
    return;
  t = tabs[sel];
  tabs[sel] = tabs[i];
  tabs[i] = t;
  sel = i;
  drawbar();
}

static void focusidx(const Arg *arg) {
  if (arg->i < ntabs)
    focus_tab(arg->i);
}

static void toggle_osd(const Arg *arg) {
  (void)arg;
  if (osd_mode == OSD_HELP)
    osd_hide();
  else {
    osd_mode = OSD_HELP;
    osd_redraw();
  }
}

static void k_newtab(const Arg *a) {
  (void)a;
  newtab();
}
static void k_killtab(const Arg *a) {
  (void)a;
  request_killtab();
}
static void k_cycle(const Arg *a) { cycle_tab(a); }
static void k_movetab(const Arg *a) { movetab(a); }
static void k_focusidx(const Arg *a) { focusidx(a); }
static void k_toggle_osd(const Arg *a) { toggle_osd(a); }
static void k_split_leader(const Arg *a) {
  (void)a;
  leader_begin();
}
static void k_pane_focus(const Arg *a) {
  if (sel >= 0)
    pane_neighbor(tabs[sel], tabs[sel]->active, a->i);
}
static void k_zoom_in(const Arg *a) {
  (void)a;
  if (sel >= 0)
    client_zoom(tabs[sel]->active, +1);
  osd_set_scale((float)((int)(osd_eff * 10 + 0.5f) + 1) / 10.0f);
}
static void k_zoom_out(const Arg *a) {
  (void)a;
  if (sel >= 0)
    client_zoom(tabs[sel]->active, -1);
  osd_set_scale((float)((int)(osd_eff * 10 + 0.5f) - 1) / 10.0f);
}
static void k_zoom_reset(const Arg *a) {
  (void)a;
  if (sel >= 0)
    client_zoom(tabs[sel]->active, 0);
  osd_set_scale(1.0f);
}

static const Key keys[] = {
    {MOD | ShiftMask, XK_Return, k_newtab, {0}},
    {MOD | ShiftMask, XK_w, k_killtab, {0}},
    {MOD, XK_Tab, k_cycle, {.i = +1}},
    {MOD | ShiftMask, XK_Tab, k_cycle, {.i = -1}},
    {MOD | ShiftMask, XK_Left, k_movetab, {.i = -1}},
    {MOD | ShiftMask, XK_Right, k_movetab, {.i = +1}},
    {MOD, XK_1, k_focusidx, {.i = 0}},
    {MOD, XK_2, k_focusidx, {.i = 1}},
    {MOD, XK_3, k_focusidx, {.i = 2}},
    {MOD, XK_4, k_focusidx, {.i = 3}},
    {MOD, XK_5, k_focusidx, {.i = 4}},
    {MOD, XK_6, k_focusidx, {.i = 5}},
    {MOD, XK_7, k_focusidx, {.i = 6}},
    {MOD, XK_8, k_focusidx, {.i = 7}},
    {MOD, XK_9, k_focusidx, {.i = 8}},
    {MOD | ShiftMask, XK_slash, k_toggle_osd, {0}},
    {MOD | ShiftMask, XK_question, k_toggle_osd, {0}},
    {MOD | ShiftMask, XK_equal, k_zoom_in, {0}},
    {MOD | ShiftMask, XK_plus, k_zoom_in, {0}},
    {MOD | ShiftMask, XK_minus, k_zoom_out, {0}},
    {MOD | ShiftMask, XK_underscore, k_zoom_out, {0}},
    {MOD | ShiftMask, XK_0, k_zoom_reset, {0}},
    {MOD | ShiftMask, XK_parenright, k_zoom_reset, {0}},
    {MOD, XK_backslash, k_split_leader, {0}},
    {MOD | ShiftMask, XK_backslash, k_split_leader, {0}},
    {MOD | Mod1Mask, XK_Left, k_pane_focus, {.i = 0}},
    {MOD | Mod1Mask, XK_Right, k_pane_focus, {.i = 1}},
    {MOD | Mod1Mask, XK_Up, k_pane_focus, {.i = 2}},
    {MOD | Mod1Mask, XK_Down, k_pane_focus, {.i = 3}},
};

static void grabkeys(Window w) {
  unsigned int mods[] = {0, LockMask, numlock, numlock | LockMask};
  KeyCode code;
  size_t i, j;
  for (i = 0; i < LEN(keys); i++) {
    code = XKeysymToKeycode(dpy, keys[i].keysym);
    if (!code)
      continue;
    for (j = 0; j < LEN(mods); j++)
      XGrabKey(dpy, code, keys[i].mod | mods[j], w, True, GrabModeAsync,
               GrabModeAsync);
  }
}

static void keypress(const XEvent *e) {
  const XKeyEvent *ev = &e->xkey;
  KeySym lo = XkbKeycodeToKeysym(dpy, ev->keycode, 0, 0);
  KeySym hi = XkbKeycodeToKeysym(dpy, ev->keycode, 0, 1);
  unsigned int st = CLEAN(ev->state);
  size_t i;
  int dir = -1;

  /* Confirmation dialog is modal: all keys go to it while active. */
  if (confirm_kind != CONF_NONE) {
    if (lo == XK_y || hi == XK_y || lo == XK_Y || hi == XK_Y ||
        lo == XK_Return || hi == XK_Return ||
        lo == XK_KP_Enter || hi == XK_KP_Enter)
      confirm_resolve(true);
    else if (lo == XK_n || hi == XK_n || lo == XK_N || hi == XK_N ||
             lo == XK_Escape || hi == XK_Escape)
      confirm_resolve(false);
    return;
  }

  /* Split leader mode: Ctrl+\ then a direction key */
  if (split_leader) {
    if (lo == XK_Escape || hi == XK_Escape ||
        lo == XK_backslash || hi == XK_backslash) {
      leader_end();
      return;
    }
    if (lo == XK_Left || hi == XK_Left)
      dir = 0;
    else if (lo == XK_Right || hi == XK_Right)
      dir = 1;
    else if (lo == XK_Up || hi == XK_Up)
      dir = 2;
    else if (lo == XK_Down || hi == XK_Down)
      dir = 3;
    else if (lo == XK_w || hi == XK_w || lo == XK_W || hi == XK_W) {
      leader_end();
      if (sel >= 0)
        request_closepane(tabs[sel]->active);
      return;
    } else if (lo == XK_Tab || hi == XK_Tab) {
      leader_end();
      cycle_panes();
      return;
    }
    leader_end();
    if (dir >= 0)
      split_pane(dir);
    return;
  }

#if VERBOSE_KEYS
  fprintf(stderr, "stab key: raw=0x%x clean=0x%x keysym=%lu/%lu symname=%s\n",
          ev->state, st, (unsigned long)lo, (unsigned long)hi,
          XKeysymToString(lo));
#endif
  for (i = 0; i < LEN(keys); i++)
    if ((keys[i].keysym == lo || keys[i].keysym == hi) &&
        CLEAN(keys[i].mod) == st) {
      keys[i].func(&keys[i].arg);
      return;
    }
}

static void updatetitle(Client *c) {
  if (!gettextprop(c->win, a_netname, c->title, sizeof c->title))
    gettextprop(c->win, XA_WM_NAME, c->title, sizeof c->title);
  if (!c->title[0])
    snprintf(c->title, sizeof c->title, "st");
  /* 容器标题始终由 stab 维护为 "stab ..."，绝不跟随 st 窗口标题变成 "st" */
  drawbar();
}

/* 在 st 子窗口上登记被动按键抓取：点击分屏内容即可切换焦点。
   GrabModeSync + ReplayPointer 让 ButtonPress 及随后的拖拽/释放事件原样重放给 st，
   不会吞掉 st 的鼠标选择复制。 */
static void grab_client_buttons(Window w) {
  int b;
  for (b = Button1; b <= Button3; b++)
    XGrabButton(dpy, b, AnyModifier, w, False, ButtonPressMask, GrabModeSync,
                GrabModeAsync, None, None);
}

static void manage(Window w) {
  long pid;
  Pending p;
  size_t idx, i;
  Client *c;
  if (getclient(w))
    return;
  pid = getpidprop(w);
  idx = npending;
  if (pid > 0) {
    for (i = 0; i < npending; i++)
      if (pending[i].pid == pid) {
        idx = i;
        break;
      }
  }
  if (idx == npending) {
    for (i = 0; i < npending; i++)
      if (pending[i].node && !pending[i].node->c) {
        idx = i;
        break;
      }
  }
  if (idx == npending)
    return; /* 不是 stab 启动的 st 窗口，忽略 */
  p = pending[idx];
  memmove(&pending[idx], &pending[idx + 1],
          (npending - idx - 1) * sizeof pending[0]);
  npending--;
  if (!p.node || p.node->c)
    return;
  XSelectInput(dpy, w,
               PropertyChangeMask | StructureNotifyMask | EnterWindowMask);
  grab_client_buttons(w);
  c = xmalloc(sizeof *c);
  memset(c, 0, sizeof *c);
  c->win = w;
  c->pid = p.pid;
  c->node = p.node;
  c->tab = p.tab;
  c->zoom = p.zoom;
  snprintf(c->title, sizeof c->title, "st");
  p.node->c = c;
  xembed_notify(w);
  apply_pane_zoom(c);
  focus(c);
}

/* 把一个窗格从布局树摘掉：不依赖窗口是否已经销毁。
   关闭窗格时先走这里让界面立刻更新，再去结束 st 进程 */
static void remove_client(Client *c) {
  Tab *t;
  Node *leaf, *parent = NULL, **pslot = NULL, *sibling;
  int ti = -1, i;
  bool was_sel, was_active;
  if (!c)
    return;
  t = c->tab;
  leaf = c->node;
  if (confirm_kind == CONF_CLOSE_PANE && confirm_target == c->win)
    confirm_hide();
  if (kill_pending_win == c->win)
    kill_pending_win = None;

  findleafparent(t, leaf, &parent, &pslot);
  if (!parent || !pslot) {
    /* 根就是叶子：标签将变空 */
    t->root = NULL;
  } else {
    sibling = (parent->a == leaf) ? parent->b : parent->a;
    /* 用兄弟节点替换整个分裂节点（pslot 指向祖父或 t->root） */
    *pslot = sibling;
    if (parent->a == leaf)
      parent->a = NULL;
    else
      parent->b = NULL;
    free(parent);
  }
  was_active = (t->active == c);
  free(leaf);
  free(c);

  if (!t->root) {
    for (i = 0; i < ntabs; i++)
      if (tabs[i] == t) {
        ti = i;
        break;
      }
    was_sel = (sel >= 0 && tabs[sel] == t);
    if (ti >= 0) {
      memmove(&tabs[ti], &tabs[ti + 1],
              (ntabs - ti - 1) * sizeof *tabs);
      ntabs--;
      if (ntabs > 0)
        tabs = xrealloc(tabs, ntabs * sizeof *tabs);
      else {
        free(tabs);
        tabs = NULL;
      }
    }
    free(t);
    if (ntabs == 0) {
      sel = -1;
      last_cwd[0] = '\0';
      snprintf(last_wmtitle, sizeof last_wmtitle, "stab");
      xsettitle(win, "stab");
      drawbar();
      running = false;
      return;
    }
    if (sel > ti)
      sel--;
    if (sel >= ntabs)
      sel = ntabs - 1;
    if (was_sel) {
      /* 关闭当前标签时向左邻居回退，最左标签则落到新的第一个 */
      int target = ti > 0 ? ti - 1 : 0;
      if (target >= ntabs)
        target = ntabs - 1;
      focus_tab(target);
    } else {
      layout_apply(tabs[sel]);
      drawbar();
    }
    return;
  }
  {
    if (was_active) {
      ClientList l = tabclients(t);
      Client *next = l.n > 0 ? l.v[0] : NULL;
      free(l.v);
      t->active = NULL;
      if (t == tabs[sel] && next)
        focus(next);
      else
        drawbar();
    } else {
      drawbar();
    }
  }
}

/* 关闭整个标签（包含它所有的分屏窗格），其它标签及其分屏不受影响 */
static void close_wholetab(Tab *t) {
  ClientList l;
  int ti = -1, i;
  bool was_sel;
  if (!t)
    return;
  l = tabclients(t);
  for (i = 0; i < l.n; i++) {
    Client *c = l.v[i];
    if (kill_pending_win == c->win)
      kill_pending_win = None;
    XUnmapWindow(dpy, c->win);
    do_killtab_window(c->win);
    free(c);
  }
  free(l.v);
  for (i = 0; i < ntabs; i++)
    if (tabs[i] == t) {
      ti = i;
      break;
    }
  was_sel = (sel >= 0 && tabs[sel] == t);
  if (ti >= 0) {
    memmove(&tabs[ti], &tabs[ti + 1], (ntabs - ti - 1) * sizeof *tabs);
    ntabs--;
    if (ntabs > 0)
      tabs = xrealloc(tabs, ntabs * sizeof *tabs);
    else {
      free(tabs);
      tabs = NULL;
    }
  }
  freenode(t->root);
  free(t);
  if (ntabs == 0) {
    sel = -1;
    last_cwd[0] = '\0';
    snprintf(last_wmtitle, sizeof last_wmtitle, "stab");
    xsettitle(win, "stab");
    drawbar();
    running = false;
    return;
  }
  if (sel > ti)
    sel--;
  if (sel >= ntabs)
    sel = ntabs - 1;
  if (was_sel) {
    /* 关闭当前标签时向左邻居回退，最左标签则落到新的第一个 */
    int target = ti > 0 ? ti - 1 : 0;
    if (target >= ntabs)
      target = ntabs - 1;
    focus_tab(target);
  } else {
    layout_apply(tabs[sel]);
    drawbar();
  }
}

/* 窗口被销毁/取消映射时同步标签栏 */
static void unmanage(Window w) { remove_client(getclient(w)); }

/* 鼠标移入窗格即聚焦，不用先点击 */
static void enternotify(const XEvent *e) {
  const XCrossingEvent *ev = &e->xcrossing;
  Client *c;
  if (ev->window == win || ev->detail == NotifyInferior)
    return;
  if (confirm_kind != CONF_NONE || split_leader || sel < 0)
    return;
  c = getclient(ev->window);
  if (c && c->tab == tabs[sel] && c != tabs[sel]->active)
    focus(c);
}

static void buttonpress(const XEvent *e) {
  const XButtonPressedEvent *ev = &e->xbutton;
  Arg a;
  int i;
  if (osd_mode == OSD_NOTICE)
    osd_hide();
  if (confirm_kind != CONF_NONE || split_leader)
    return;
  /* 点击窗格内容区：聚焦该分屏后把按键重放给 st，
     保证原有鼠标拖拽选择、双击选词、中键粘贴全部照常工作 */
  if (ev->window != win) {
    Client *c = getclient(ev->window);
    if (c && confirm_kind == CONF_NONE && !split_leader && sel >= 0 &&
        c->tab == tabs[sel] && c != tabs[sel]->active)
      focus(c);
    XAllowEvents(dpy, ReplayPointer, CurrentTime);
    XFlush(dpy);
    return;
  }
  if (ev->y > bh)
    return;
  if (ev->button == Button4 || ev->button == Button5) {
    a.i = ev->button == Button4 ? -1 : +1;
    cycle_tab(&a);
    return;
  }
  /* 标签栏中的窗格按钮 */
  for (i = 0; i < ncells; i++)
    if (ev->x >= cells[i].x && ev->x < cells[i].x + cells[i].w &&
        ev->y >= cells[i].y && ev->y < cells[i].y + cells[i].h) {
      if (ev->button == Button1)
        focus(cells[i].c);
      else if (ev->button == Button2)
        request_closepane(cells[i].c);
      return;
    }
  /* 标签按钮 */
  for (i = 0; i < ntabs; i++) {
    if (ev->x >= tabs[i]->tx && ev->x < tabs[i]->tx + tabs[i]->tw) {
      if (ev->button == Button1)
        focus_tab(i);
      else if (ev->button == Button2)
        request_closetab(tabs[i]);
      break;
    }
  }
}

static void clientmsg(const XEvent *e) {
  const XClientMessageEvent *ev = &e->xclient;
  if (ev->window == win && ev->format == 32 &&
      ev->data.l[0] == (long)a_wmdelete) {
    /* Instead of quitting immediately, show a confirmation dialog. */
    if (confirm_kind == CONF_NONE)
      confirm_show(CONF_QUIT, None, NULL);
  }
}

static void confignotify(const XEvent *e) {
  const XConfigureEvent *ev = &e->xconfigure;
  if (ev->window != win)
    return;
  if (ev->width == ww && ev->height == wh)
    return;
  ww = ev->width;
  wh = ev->height;
  XFreePixmap(dpy, pm);
  pm = XCreatePixmap(dpy, root, ww, wh, DefaultDepth(dpy, scr));
  if (sel >= 0)
    layout_apply(tabs[sel]);
  drawbar();
  if (osd_mode != OSD_NONE)
    osd_redraw();
  if (confirm_kind != CONF_NONE)
    confirm_show(confirm_kind, confirm_target, confirm_tab);
}

static void configrequest(const XEvent *e) {
  const XConfigureRequestEvent *ev = &e->xconfigurerequest;
  Client *c = getclient(ev->window);
  if (c)
    layout_apply(c->tab);
}

static void createnotify(const XEvent *e) {
  const XCreateWindowEvent *ev = &e->xcreatewindow;
  if (ev->window == win || ev->window == osd_win || ev->window == confirm_win ||
      ev->override_redirect)
    return;
  if (!getclient(ev->window))
    manage(ev->window);
}

static void destroynotify(const XEvent *e) {
  unmanage(e->xdestroywindow.window);
}

static void unmapnotify(const XEvent *e) {
  Client *c = getclient(e->xunmap.window);
  /* 切标签时 stab 主动 unmap 了其它标签的窗格，不是窗格自行消失 */
  if (c && (sel < 0 || c->tab != tabs[sel]))
    return;
  unmanage(e->xunmap.window);
}

static void expose(const XEvent *e) {
  const XExposeEvent *ev = &e->xexpose;
  if (ev->window == osd_win) {
    if (osd_mode != OSD_NONE)
      osd_redraw();
    return;
  }
  if (ev->window == confirm_win) {
    if (confirm_kind != CONF_NONE)
      confirm_draw();
    return;
  }
  if (ev->count == 0 && ev->window == win)
    drawbar();
}

static void focusin(const XEvent *e) {
  const XFocusChangeEvent *ev = &e->xfocus;
  Window focused;
  int revert;
  if (ev->mode == NotifyUngrab)
    return;
  /* 确认对话框或分屏前缀在等键盘：别把焦点抢给某个标签，顺手把 grab 补回来 */
  if (confirm_kind != CONF_NONE) {
    confirm_grab();
    return;
  }
  if (split_leader)
    return;
  XGetInputFocus(dpy, &focused, &revert);
  if (focused == win && sel >= 0 && tabs[sel]->active)
    focus(tabs[sel]->active);
}

static void maprequest(const XEvent *e) {
  const XMapRequestEvent *ev = &e->xmaprequest;
  Client *c = getclient(ev->window);
  if (!c)
    manage(ev->window);
  XMapWindow(dpy, ev->window);
  c = getclient(ev->window);
  if (c)
    focus(c);
}

static void propertynotify(const XEvent *e) {
  const XPropertyEvent *ev = &e->xproperty;
  XWMHints *h;
  bool urg;
  Client *c = getclient(ev->window);
  if (!c)
    return;
  if (ev->atom == XA_WM_NAME || ev->atom == a_netname) {
    updatetitle(c);
    return;
  }
  if (ev->atom != XA_WM_HINTS)
    return;
  h = XGetWMHints(dpy, c->win);
  urg = h && (h->flags & XUrgencyHint);
  if (h)
    XFree(h);
  if (urg && c != c->tab->active && !c->urgent) {
    c->urgent = true;
    recomputeurgency();
    drawbar();
  } else if (!urg && c->urgent) {
    c->urgent = false;
    recomputeurgency();
    drawbar();
  }
}

static void (*handler[LASTEvent])(const XEvent *) = {
    [ButtonPress] = buttonpress,
    [ClientMessage] = clientmsg,
    [ConfigureNotify] = confignotify,
    [ConfigureRequest] = configrequest,
    [CreateNotify] = createnotify,
    [DestroyNotify] = destroynotify,
    [EnterNotify] = enternotify,
    [Expose] = expose,
    [FocusIn] = focusin,
    [KeyPress] = keypress,
    [MapRequest] = maprequest,
    [PropertyNotify] = propertynotify,
    [UnmapNotify] = unmapnotify,
};

static int xerror(Display *dpy, XErrorEvent *ee) {
  if (ee->error_code == BadWindow ||
      (ee->request_code == X_SetInputFocus && ee->error_code == BadMatch) ||
      (ee->request_code == X_ConfigureWindow && ee->error_code == BadMatch) ||
      (ee->request_code == X_GrabKey && ee->error_code == BadAccess) ||
      (ee->request_code == X_CopyArea && ee->error_code == BadDrawable))
    return 0;
  fprintf(stderr, "stab: xerror: request=%d error=%d\n", ee->request_code,
          ee->error_code);
  return xerrorxlib(dpy, ee);
}

static void setup(const char *geometry) {
  struct sigaction sa;
  XClassHint ch;
  XSizeHints *sh;
  bool isfixed = false;
  int bitm, tx = 0, ty = 0, tw = 0, th = 0;
  long pid;
  if (!setlocale(LC_CTYPE, "") || !XSupportsLocale())
    fprintf(stderr, "stab: no locale support\n");
  if (!(dpy = XOpenDisplay(NULL)))
    die("stab: cannot open display");
  scr = DefaultScreen(dpy);
  root = RootWindow(dpy, scr);
  if (!(font = XftFontOpenName(dpy, scr, fontname)) &&
      !(font = XftFontOpenName(dpy, scr, "fixed")))
    die("stab: cannot load font '%s'\n", fontname);
  rowh = font->ascent + font->descent + 8;
  bh = rowh + 1; /* 单行紧凑标签栏 + 1px 底边线 */
  c_border = color(col_border);
  c_bar = color(col_bar);
  c_tfg = color(col_tabfg);
  c_tbg = color(col_tabbg);
  c_sfg = color(col_selfg);
  c_sbg = color(col_selbg);
  c_urgfg = color(col_urgfg);
  c_urgbg = color(col_urgbg);
  c_dim = color(col_dim);
  c_osd_bg = color(col_osd_bg);
  c_osd_fg = color(col_osd_fg);
  a_xembed = XInternAtom(dpy, "_XEMBED", False);
  a_wmprotocols = XInternAtom(dpy, "WM_PROTOCOLS", False);
  a_wmdelete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
  a_netname = XInternAtom(dpy, "_NET_WM_NAME", False);
  a_netstate = XInternAtom(dpy, "_NET_WM_STATE", False);
  a_fullscreen = XInternAtom(dpy, "_NET_WM_STATE_FULLSCREEN", False);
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
    if ((bitm & XNegative) && wx == 0)
      wx = -1;
    if ((bitm & YNegative) && wy == 0)
      wy = -1;
    if (bitm & (WidthValue | HeightValue))
      isfixed = true;
    if (wx < 0)
      wx = DisplayWidth(dpy, scr) + wx - ww;
    if (wy < 0)
      wy = DisplayHeight(dpy, scr) + wy - wh;
  }
  /* 容器背景即窗格分隔线颜色 */
  win = XCreateSimpleWindow(dpy, root, wx, wy, ww, wh, 0, c_border.pixel,
                            c_border.pixel);
  XMapRaised(dpy, win);
  XSelectInput(dpy, win,
               SubstructureRedirectMask | SubstructureNotifyMask |
                   ButtonPressMask | ExposureMask | KeyPressMask |
                   FocusChangeMask | PropertyChangeMask | StructureNotifyMask);
  grabkeys(win);
  ch.res_name = (char *)"stab";
  ch.res_class = (char *)"Stab";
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
  snprintf(last_wmtitle, sizeof last_wmtitle, "stab");
  xsettitle(win, "stab");
  pid = (long)getpid();
  XChangeProperty(dpy, win, a_netpid, XA_CARDINAL, 32, PropModeReplace,
                  (unsigned char *)&pid, 1);
  xerrorxlib = XSetErrorHandler(xerror);
  pm = XCreatePixmap(dpy, root, ww, wh, DefaultDepth(dpy, scr));
  gc = XCreateGC(dpy, root, 0, NULL);
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_NOCLDSTOP | SA_NOCLDWAIT | SA_RESTART;
  sa.sa_handler = SIG_IGN;
  sigaction(SIGCHLD, &sa, NULL);
  while (waitpid(-1, NULL, WNOHANG) > 0)
    ;
}

static void cleanup(void) {
  int i;
  for (i = 0; i < ntabs; i++) {
    ClientList l = tabclients(tabs[i]);
    int j;
    for (j = 0; j < l.n; j++)
      XKillClient(dpy, l.v[j]->win);
    free(l.v);
    freetab(tabs[i]);
  }
  free(tabs);
  free(cells);
  /* 乐观关闭后可能还有进程没走完，退出前一起收掉 */
  if (kill_pending_win != None)
    XKillClient(dpy, kill_pending_win);
  XSync(dpy, False);
  if (osd_font_owned && osd_font)
    XftFontClose(dpy, osd_font);
  if (osd_win != None)
    XDestroyWindow(dpy, osd_win);
  if (confirm_kb_grabbed || leader_kb_grabbed) {
    XUngrabKeyboard(dpy, CurrentTime);
    confirm_kb_grabbed = false;
    leader_kb_grabbed = false;
  }
  if (confirm_win != None)
    XDestroyWindow(dpy, confirm_win);
  XFreePixmap(dpy, pm);
  XFreeGC(dpy, gc);
  XDestroyWindow(dpy, win);
  XCloseDisplay(dpy);
}

/* 等待 WM_DELETE_WINDOW 生效：窗口自行消失就收工，超时还没消失
   （st 挂起 / 卡在退出流程 / 嵌在容器里忽略关闭消息）就强制摘掉它的 X 连接，
   保证"确认关闭"之后窗格一定会消失 */
static void tick_kill(void) {
  XWindowAttributes wa;
  if (kill_pending_win == None)
    return;
  if (!XGetWindowAttributes(dpy, kill_pending_win, &wa)) {
    kill_pending_win = None;
    return;
  }
  if (kill_wait_ticks-- > 0)
    return;
  XKillClient(dpy, kill_pending_win);
  kill_pending_win = None;
}

static void check_cwd(void) {
  char cwd[PATH_MAX];
  cwd[0] = '\0';
  if (sel >= 0 && tabs[sel]->active &&
      tabdir(tabs[sel]->active, cwd, sizeof cwd) && strcmp(cwd, last_cwd)) {
    snprintf(last_cwd, sizeof last_cwd, "%s", cwd);
    drawbar();
  }
}

static void run(void) {
  XEvent ev;
  fd_set fds;
  struct timeval tv;
  int xfd = ConnectionNumber(dpy), r;
  drawbar();
  newtab();
  while (running) {
    while (XPending(dpy)) {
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
    tv.tv_sec = 0;
    tv.tv_usec = 100000; /* 100ms，一个 tick */
    r = select(xfd + 1, &fds, NULL, NULL, &tv);
    if (r < 0) {
      if (errno == EINTR)
        continue;
      die("stab: select:");
    }
    if (r == 0) {
      tick_kill();
      check_cwd();
      if (osd_mode == OSD_NOTICE && --osd_notice_ticks <= 0)
        osd_hide();
    }
  }
}

int main(int argc, char **argv) {
  const char *geometry = NULL;
  int i;
  for (i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "-g") && i + 1 < argc)
      geometry = argv[++i];
    else if (!strcmp(argv[i], "-s") && i + 1 < argc) {
      strncpy(st_path, argv[++i], sizeof(st_path) - 1);
      st_path[sizeof(st_path) - 1] = '\0';
    } else if (!strcmp(argv[i], "-p") && i + 1 < argc) {
      osd_scale = (float)atof(argv[++i]);
      if (osd_scale < 0.5f)
        osd_scale = 0.5f;
      if (osd_scale > 4.0f)
        osd_scale = 4.0f;
    } else if (!strcmp(argv[i], "-v"))
      die("stab-" VERSION "\n");
    else if (!strcmp(argv[i], "-h")) {
      usage();
      return 0;
    } else
      die("usage: stab [-g geometry] [-s st-path] [-p scale] [-v] [-h]\n");
  }
  setup(geometry);
  run();
  cleanup();
  return EXIT_SUCCESS;
}
