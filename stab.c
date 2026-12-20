#define _POSIX_C_SOURCE 200809L
#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/Xft/Xft.h>
#include <X11/Xlib.h>
#include <X11/Xproto.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <errno.h>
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

#define VERBOSE_KEYS 1

#define LEN(a) (sizeof(a) / sizeof((a)[0]))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) < (b) ? (b) : (a))
#define CLEAN(m) ((m) & ~(numlock | LockMask))
#define VERSION "0.2"

#define XEMBED_EMBEDDED_NOTIFY 0

static const char *fontname = "monospace:size=10";
static const char *col_bg = "#1e1e2e";
static const char *col_bar = "#181825";
static const char *col_tabfg = "#cdd6f4";
static const char *col_tabbg = "#313244";
static const char *col_selfg = "#11111b";
static const char *col_selbg = "#89b4fa";
static const char *col_urgfg = "#11111b";
static const char *col_urgbg = "#f38ba8";
static const char *col_dim = "#7f849c";
static const char *col_osd_bg = "#11111b";
static const char *col_osd_fg = "#cdd6f4";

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

typedef struct {
  Window win;
  pid_t pid;
  pid_t shell;
  char title[256];
  bool urgent;
  int tx, tw;
} Client;

typedef enum { CONF_NONE = 0, CONF_QUIT, CONF_CLOSE_TAB } ConfirmKind;

static Display *dpy;
static int scr;
static Window root, win;
static int wx, wy, ww = 1000, wh = 700, bh;
static unsigned int numlock;
static XftFont *font;
static XftColor c_bg, c_bar, c_tfg, c_tbg, c_sfg, c_sbg, c_urgfg, c_urgbg,
    c_dim, c_osd_bg, c_osd_fg;
static GC gc;
static Pixmap pm;
static Atom a_xembed, a_wmprotocols, a_wmdelete, a_netname, a_netstate,
    a_fullscreen;
static Client **clients;
static int nclients, sel = -1, lastsel = -1;
static bool running = true;
static int (*xerrorxlib)(Display *, XErrorEvent *);
static pid_t pending[64];
static size_t npending;
static char st_path[PATH_MAX] = "st";

static bool show_osd = false;
static Window osd_win = None;
static XftFont *osd_font;
static bool osd_font_owned;
static float osd_font_scale;
static float osd_eff = 1.0f;
static float osd_scale = 2.0f;

/* Confirmation dialog state */
static ConfirmKind confirm_kind = CONF_NONE;
static Window confirm_target = None;
static Window confirm_win = None;
static bool confirm_kb_grabbed = false;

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
  puts("stab - 带标签页的 st 容器");
  puts("用法：");
  puts("  stab [选项]");
  puts("选项：");
  puts("  -g 几何尺寸    例如：800x500+100+100 或 -800x500（靠右）");
  puts("  -s 路径        指定 st 可执行文件路径，默认 st");
  puts("  -p 倍数        帮助面板缩放倍数，0.5~4.0，默认 1.0");
  puts("  -v             打印版本");
  puts("  -h             显示帮助文档");
  puts("快捷键：");
  puts("  Ctrl+Shift+Return   新建标签，继承当前标签工作目录");
  puts("  Ctrl+Shift+W        关闭当前标签（弹出确认）");
  puts("  Ctrl+Tab            正向顺序切换标签");
  puts("  Ctrl+Shift+Tab      反向顺序切换标签");
  puts("  Ctrl+Shift+Left     左移当前标签");
  puts("  Ctrl+Shift+Right    右移当前标签");
  puts("  Ctrl+1 ~ Ctrl+9     直接跳到第 1~9 号标签");
  puts("  Ctrl+Shift+/        弹出本帮助提示（OSD 面板）");
  puts("  Ctrl+Shift+= / -    放大 / 缩小 OSD 面板");
  puts("鼠标：");
  puts("  点击标签栏标签：聚焦；中键点击：关闭标签（弹出确认）");
  puts("  滚轮上下：顺序切换标签");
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

static int getclient(Window w) {
  int i;
  for (i = 0; i < nclients; i++)
    if (clients[i]->win == w)
      return i;
  return -1;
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
static void remove_client(int i);

static const char *confirm_msg(ConfirmKind kind) {
  if (kind == CONF_QUIT)
    return "Quit stab?  All tabs will be closed.";
  if (nclients <= 1)
    return "Close last tab?  stab will exit.";
  return "Close this tab?  The session will be terminated.";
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
    /* 目标不理会 WM_DELETE_WINDOW（挂起、卡在退出流程）时标签会一直留着，
       登记超时兜底，确认关闭的标签最终一定消失 */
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
  confirm_hide();
  /* 对话框 unmapped 后容器自身收不到绘制，主动重绘标签栏，清掉残留像素 */
  drawbar();
  if (!ok)
    return;
  if (kind == CONF_QUIT) {
    running = false;
  } else if (kind == CONF_CLOSE_TAB) {
    int i = getclient(target);
    /* 乐观关闭：先在本地摘掉标签并让窗口让位，界面零延迟更新；
       结束 st 进程放到后面异步做，不再等它的 DestroyNotify */
    if (i >= 0)
      remove_client(i);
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

static void confirm_show(ConfirmKind kind, Window target) {
  const char *msg, *hint;
  XSetWindowAttributes swa;
  int pad = 16, gap = 6, lh, w, h, x, y, mw, hw;

  confirm_kind = kind;
  confirm_target = target;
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

static void request_killtab(void) {
  if (sel < 0 || confirm_kind != CONF_NONE)
    return;
  confirm_show(CONF_CLOSE_TAB, clients[sel]->win);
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

static void recomputeurgency(void) {
  int i;
  bool urg = false;
  for (i = 0; i < nclients; i++)
    if (clients[i]->urgent) {
      urg = true;
      break;
    }
  setcontainerurgency(urg);
}

static void drawtext(int x, int w, const char *s, XftColor *fg, XftColor *bg) {
  char buf[640];
  const char *ell = "...";
  XftDraw *d;
  XRectangle r;
  int len, y;
  r.x = (short)x;
  r.y = 0;
  r.width = (unsigned short)w;
  r.height = (unsigned short)bh;
  XSetForeground(dpy, gc, bg->pixel);
  XFillRectangles(dpy, pm, gc, &r, 1);
  if (!s || !*s || w <= 12)
    return;
  len = (int)strlen(s);
  if (len > (int)sizeof buf - 4)
    len = (int)sizeof buf - 4;
  while (len > 0 && textwn(s, len) > w - 10)
    len--;
  if (len == 0)
    return;
  memcpy(buf, s, len);
  if (s[len]) {
    memcpy(buf + len, ell, 3);
    len += 3;
  }
  buf[len] = '\0';
  y = (bh + font->ascent - font->descent) / 2;
  d = XftDrawCreate(dpy, pm, DefaultVisual(dpy, scr),
                    DefaultColormap(dpy, scr));
  XftDrawStringUtf8(d, fg, font, x + 5, y, (const FcChar8 *)buf, len);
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

static void osd_show(void) {
  static const char *help[] = {
      "Ctrl+Shift+Return    new tab",
      "Ctrl+Shift+W         close tab (confirm)",
      "Ctrl+Tab / Ctrl+Shift+Tab    cycle",
      "Ctrl+Shift+Left/Right        move",
      "Ctrl+1..9            jump",
      "Ctrl+Shift+= / -     panel scale",
      "Ctrl+Shift+?         toggle this panel",
  };
  char title[64];
  XSetWindowAttributes swa;
  XftFont *f = NULL;
  XftDraw *d;
  float s;
  int i, k, x, y, w = 0, h = 0, lh = 0, n, maxw, pad = 0, gap = 0;
  n = (int)LEN(help) + 1;
  for (k = (int)(osd_scale * 10 + 0.5f); k >= 5; k--) {
    s = (float)k / 10.0f;
    f = osd_font_at(s);
    pad = (int)(12 * s + 0.5f);
    gap = (int)(4 * s + 0.5f);
    lh = f->ascent + f->descent + gap;
    snprintf(title, sizeof title, "stab help   x%.1f", s);
    maxw = textwf(f, title);
    for (i = 0; i < (int)LEN(help); i++)
      maxw = MAX(maxw, textwf(f, help[i]));
    w = maxw + pad * 2;
    h = n * lh + pad * 2;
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
  d = XftDrawCreate(dpy, osd_win, DefaultVisual(dpy, scr),
                    DefaultColormap(dpy, scr));
  y = pad + f->ascent;
  XftDrawStringUtf8(d, &c_osd_fg, f, pad, y, (const FcChar8 *)title,
                    (int)strlen(title));
  y += lh;
  for (i = 0; i < (int)LEN(help); i++) {
    XftDrawStringUtf8(d, &c_osd_fg, f, pad, y, (const FcChar8 *)help[i],
                      (int)strlen(help[i]));
    y += lh;
  }
  XftDrawDestroy(d);
  XFlush(dpy);
}

static void osd_set_scale(float s) {
  if (s < 0.5f)
    s = 0.5f;
  if (s > 4.0f)
    s = 4.0f;
  if (s == osd_scale)
    return;
  osd_scale = s;
  if (show_osd)
    osd_show();
}

static void osd_hide(void) {
  if (osd_win != None) {
    XUnmapWindow(dpy, osd_win);
    XFlush(dpy);
  }
}

static void drawbar(void) {
  char label[320];
  char cwd[PATH_MAX];
  const char *d;
  int i, x, tw, w, avail;
  XSetForeground(dpy, gc, c_bar.pixel);
  XFillRectangle(dpy, pm, gc, 0, 0, ww, bh);
  if (nclients == 0) {
    const char *hint = "stab  |  Ctrl+Shift+Return: 新建终端";
    w = textw(hint);
    drawtext((ww - w) / 2, w + 10, hint, &c_dim, &c_bar);
    goto commit;
  }
  tw = MIN(240, ww / nclients);
  x = 0;
  for (i = 0; i < nclients; i++) {
    Client *c = clients[i];
    XftColor *fg = &c_tfg;
    XftColor *bg = &c_tbg;
    if (i == sel) {
      fg = &c_sfg;
      bg = &c_sbg;
    } else if (c->urgent) {
      fg = &c_urgfg;
      bg = &c_urgbg;
    }
    snprintf(label, sizeof label, "%d  %s", i + 1, c->title);
    c->tx = x;
    c->tw = tw;
    drawtext(x, tw, label, fg, bg);
    x += tw;
  }
  if (sel >= 0 && tabdir(clients[sel], cwd, sizeof cwd)) {
    avail = ww - x - 8;
    if (avail > 30) {
      d = cwd;
      while (*d && textw(d) > avail - 10) {
        d++;
        while ((*d & 0xC0) == 0x80)
          d++;
      }
      w = textw(d);
      drawtext(ww - w - 2, w + 4, d, &c_dim, &c_bar);
    }
  }
commit:
  /* 只回贴标签栏那一条：整窗拷贝等于每次刷新都把整个窗口像素搬一遍 */
  XCopyArea(dpy, pm, win, gc, 0, 0, ww, bh, 0, 0);
  XFlush(dpy);
}

static void resize(int i, int w, int h) {
  XWindowChanges wc;
  XConfigureEvent ce;
  if (i < 0)
    return;
  wc.x = 0;
  wc.y = bh;
  wc.width = w;
  wc.height = h;
  wc.border_width = 0;
  wc.sibling = 0;
  wc.stack_mode = Above;
  XConfigureWindow(dpy, clients[i]->win,
                   CWX | CWY | CWWidth | CWHeight | CWBorderWidth, &wc);
  memset(&ce, 0, sizeof ce);
  ce.type = ConfigureNotify;
  ce.display = dpy;
  ce.event = clients[i]->win;
  ce.window = clients[i]->win;
  ce.x = 0;
  ce.y = bh;
  ce.width = w;
  ce.height = h;
  ce.border_width = 0;
  ce.above = None;
  ce.override_redirect = False;
  XSendEvent(dpy, clients[i]->win, False, StructureNotifyMask, (XEvent *)&ce);
}

static void focus(int i) {
  XWMHints *h;
  if (i < 0 || i >= nclients)
    return;
  resize(i, ww, wh - bh);
  XRaiseWindow(dpy, clients[i]->win);
  XSetInputFocus(dpy, clients[i]->win, RevertToParent, CurrentTime);
  xsettitle(win, clients[i]->title);
  if (clients[i]->urgent) {
    clients[i]->urgent = false;
    if ((h = XGetWMHints(dpy, clients[i]->win))) {
      h->flags &= ~XUrgencyHint;
      XSetWMHints(dpy, clients[i]->win, h);
      XFree(h);
    }
    recomputeurgency();
  }
  if (sel != i) {
    lastsel = sel;
    sel = i;
  }
  if (show_osd && osd_win != None)
    XRaiseWindow(dpy, osd_win);
  if (confirm_win != None && confirm_kind != CONF_NONE)
    XRaiseWindow(dpy, confirm_win);
  drawbar();
}

static void newtab(void) {
  char cwd[PATH_MAX];
  const char *dir = NULL;
  pid_t pid;
  if (sel >= 0 && tabdir(clients[sel], cwd, sizeof cwd))
    dir = cwd;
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
  if (pid > 0 && npending < LEN(pending))
    pending[npending++] = pid;
}

static void cycle_tab(const Arg *arg) {
  int i;
  if (nclients == 0)
    return;
  if (arg->i > 0)
    i = (sel + 1) % nclients;
  else
    i = (sel - 1 + nclients) % nclients;
  focus(i);
}

static void movetab(const Arg *arg) {
  Client *c;
  int i;
  if (sel < 0)
    return;
  i = (sel + arg->i + nclients) % nclients;
  if (i == sel)
    return;
  c = clients[sel];
  clients[sel] = clients[i];
  clients[i] = c;
  sel = i;
  drawbar();
}

static void focusidx(const Arg *arg) {
  if (arg->i < nclients)
    focus(arg->i);
}

static void toggle_osd(const Arg *arg) {
  (void)arg;
  show_osd = !show_osd;
  if (show_osd)
    osd_show();
  else
    osd_hide();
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

static void k_scale_up(const Arg *a) {
  (void)a;
  osd_set_scale((float)((int)(osd_eff * 10 + 0.5f) + 1) / 10.0f);
}

static void k_scale_down(const Arg *a) {
  (void)a;
  osd_set_scale((float)((int)(osd_eff * 10 + 0.5f) - 1) / 10.0f);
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
    {MOD | ShiftMask, XK_equal, k_scale_up, {0}},
    {MOD | ShiftMask, XK_minus, k_scale_down, {0}},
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
  XKeyEvent *ev = (XKeyEvent *)&e->xkey;
  KeySym lo = XkbKeycodeToKeysym(dpy, ev->keycode, 0, 0);
  KeySym hi = XkbKeycodeToKeysym(dpy, ev->keycode, 0, 1);
  unsigned int raw = ev->state;
  unsigned int st = CLEAN(raw);
  size_t i;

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

#if VERBOSE_KEYS
  fprintf(stderr, "stab key: raw=0x%x clean=0x%x keysym=%lu/%lu symname=%s\n",
          raw, st, (unsigned long)lo, (unsigned long)hi, XKeysymToString(lo));
#endif
  for (i = 0; i < LEN(keys); i++)
    if ((keys[i].keysym == lo || keys[i].keysym == hi) &&
        CLEAN(keys[i].mod) == st) {
      keys[i].func(&keys[i].arg);
      return;
    }
}

static void xembed_notify(Window w) {
  XEvent e;
  memset(&e, 0, sizeof e);
  e.xclient.type = ClientMessage;
  e.xclient.window = w;
  e.xclient.message_type = a_xembed;
  e.xclient.format = 32;
  e.xclient.data.l[0] = CurrentTime;
  e.xclient.data.l[1] = XEMBED_EMBEDDED_NOTIFY;
  e.xclient.data.l[2] = 0;
  e.xclient.data.l[3] = (long)win;
  e.xclient.data.l[4] = 0;
  XSendEvent(dpy, w, False, NoEventMask, &e);
}

static void updatetitle(int i) {
  if (!gettextprop(clients[i]->win, a_netname, clients[i]->title,
                   sizeof clients[i]->title))
    gettextprop(clients[i]->win, XA_WM_NAME, clients[i]->title,
                sizeof clients[i]->title);
  if (!clients[i]->title[0])
    snprintf(clients[i]->title, sizeof clients[i]->title, "st");
  if (i == sel)
    xsettitle(win, clients[i]->title);
  drawbar();
}

static void manage(Window w) {
  Client *c;
  int pos;
  pid_t pid = 0;
  if (getclient(w) >= 0)
    return;
  if (npending > 0) {
    pid = pending[0];
    memmove(pending, pending + 1, --npending * sizeof pending[0]);
  }
  XSelectInput(dpy, w, PropertyChangeMask | StructureNotifyMask);
  c = xmalloc(sizeof *c);
  c->win = w;
  c->pid = pid;
  c->shell = 0;
  snprintf(c->title, sizeof c->title, "st");
  c->urgent = false;
  c->tx = c->tw = 0;
  pos = sel >= 0 ? MIN(sel + 1, nclients) : nclients;
  clients = xrealloc(clients, (nclients + 1) * sizeof *clients);
  if (pos < nclients)
    memmove(&clients[pos + 1], &clients[pos],
            (nclients - pos) * sizeof *clients);
  clients[pos] = c;
  nclients++;
  xembed_notify(w);
  XMapWindow(dpy, w);
  focus(pos);
}

/* 把一个标签从标签栏摘掉：不依赖窗口是否已经销毁。
   关闭标签时先走这里让界面立刻更新，再去结束 st 进程 */
static void remove_client(int i) {
  if (i < 0 || i >= nclients)
    return;
  /* If the tab we were asking to close disappears on its own, cancel dialog. */
  if (confirm_kind == CONF_CLOSE_TAB && clients[i]->win == confirm_target)
    confirm_hide();
  if (clients[i]->win == kill_pending_win)
    kill_pending_win = None;
  free(clients[i]);
  if (nclients > 1) {
    memmove(&clients[i], &clients[i + 1], (nclients - i - 1) * sizeof *clients);
    clients = xrealloc(clients, (nclients - 1) * sizeof *clients);
  } else {
    free(clients);
    clients = NULL;
  }
  nclients--;
  if (nclients == 0) {
    sel = lastsel = -1;
    xsettitle(win, "stab");
    drawbar();
    running = false;
    return;
  }
  if (lastsel >= nclients)
    lastsel = nclients - 1;
  else if (lastsel > i)
    lastsel--;
  if (i == sel)
    focus(lastsel >= 0 ? lastsel : 0);
  else {
    if (sel > i)
      sel--;
    drawbar();
  }
}

/* 窗口被销毁/取消映射时同步标签栏 */
static void unmanage(int i) { remove_client(i); }

static void buttonpress(const XEvent *e) {
  const XButtonPressedEvent *ev = &e->xbutton;
  Arg a;
  int i;
  if (confirm_kind != CONF_NONE)
    return;
  if (ev->window != win || ev->y > bh)
    return;
  if (ev->button == Button4 || ev->button == Button5) {
    a.i = ev->button == Button4 ? -1 : +1;
    cycle_tab(&a);
    return;
  }
  for (i = 0; i < nclients; i++) {
    if (ev->x >= clients[i]->tx && ev->x < clients[i]->tx + clients[i]->tw) {
      if (ev->button == Button1)
        focus(i);
      else if (ev->button == Button2) {
        if (confirm_kind == CONF_NONE)
          confirm_show(CONF_CLOSE_TAB, clients[i]->win);
      }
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
      confirm_show(CONF_QUIT, None);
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
    resize(sel, ww, wh - bh);
  drawbar();
  if (show_osd)
    osd_show();
  if (confirm_kind != CONF_NONE)
    confirm_show(confirm_kind, confirm_target);
}

static void configrequest(const XEvent *e) {
  const XConfigureRequestEvent *ev = &e->xconfigurerequest;
  int i;
  if ((i = getclient(ev->window)) >= 0)
    resize(i, ww, wh - bh);
}

static void createnotify(const XEvent *e) {
  const XCreateWindowEvent *ev = &e->xcreatewindow;
  if (ev->window == win || ev->window == osd_win || ev->window == confirm_win ||
      ev->override_redirect)
    return;
  if (getclient(ev->window) < 0)
    manage(ev->window);
}

static void destroynotify(const XEvent *e) {
  unmanage(getclient(e->xdestroywindow.window));
}

static void unmapnotify(const XEvent *e) {
  unmanage(getclient(e->xunmap.window));
}

static void expose(const XEvent *e) {
  const XExposeEvent *ev = &e->xexpose;
  if (ev->window == osd_win) {
    if (show_osd)
      osd_show();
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
  /* 确认对话框在等键盘：别把焦点抢给某个标签，顺手把 grab 补回来 */
  if (confirm_kind != CONF_NONE) {
    confirm_grab();
    return;
  }
  XGetInputFocus(dpy, &focused, &revert);
  if (focused == win && nclients > 0)
    focus(sel);
}

static void maprequest(const XEvent *e) {
  const XMapRequestEvent *ev = &e->xmaprequest;
  int i;
  if ((i = getclient(ev->window)) < 0) {
    manage(ev->window);
    i = getclient(ev->window);
  }
  XMapWindow(dpy, ev->window);
  if (i >= 0)
    focus(i);
}

static void propertynotify(const XEvent *e) {
  const XPropertyEvent *ev = &e->xproperty;
  XWMHints *h;
  bool urg;
  int i;
  if ((i = getclient(ev->window)) < 0)
    return;
  if (ev->atom == XA_WM_NAME || ev->atom == a_netname) {
    updatetitle(i);
    return;
  }
  if (ev->atom != XA_WM_HINTS)
    return;
  h = XGetWMHints(dpy, clients[i]->win);
  urg = h && (h->flags & XUrgencyHint);
  if (h)
    XFree(h);
  if (urg && i != sel && !clients[i]->urgent) {
    clients[i]->urgent = true;
    recomputeurgency();
    drawbar();
  } else if (!urg && clients[i]->urgent) {
    clients[i]->urgent = false;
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
  bh = font->ascent + font->descent + 8;
  c_bg = color(col_bg);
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
  win =
      XCreateSimpleWindow(dpy, root, wx, wy, ww, wh, 0, c_bg.pixel, c_bg.pixel);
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
  xsettitle(win, "stab");
  pid = (long)getpid();
  XChangeProperty(dpy, win, XInternAtom(dpy, "_NET_WM_PID", False), XA_CARDINAL,
                  32, PropModeReplace, (unsigned char *)&pid, 1);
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
  for (i = 0; i < nclients; i++)
    XKillClient(dpy, clients[i]->win);
  /* 乐观关闭后可能还有进程没走完，退出前一起收掉 */
  if (kill_pending_win != None) {
    XKillClient(dpy, kill_pending_win);
    kill_pending_win = None;
  }
  XSync(dpy, False);
  for (i = 0; i < nclients; i++)
    free(clients[i]);
  free(clients);
  if (osd_font_owned && osd_font)
    XftFontClose(dpy, osd_font);
  if (osd_win != None)
    XDestroyWindow(dpy, osd_win);
  if (confirm_kb_grabbed) {
    XUngrabKeyboard(dpy, CurrentTime);
    confirm_kb_grabbed = false;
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
   保证"确认关闭"之后标签一定会消失 */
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
    if (r == 0)
      tick_kill();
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

