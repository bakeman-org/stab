/* 右侧导航滚动条：命中、拖拽与绘制（由 st.c 在全局定义后包含） */

#define SB_ARROW 12

static int sbmaxscroll(void) {
  return MAX(0, MIN(histused, HISTSIZE - term.row));
}

/* 上下箭头占用固定高度，中间才是可拖动的轨道 */
static int sbarrow(void) { return MIN(SB_ARROW, MAX(0, win.th / 4)); }

static int sbtrack(void) { return MAX(0, win.th - 2 * sbarrow()); }

static int sbthumbheight(void) {
  int track = sbtrack(), total = sbmaxscroll() + term.row;

  if (track <= 0)
    return 0;
  return MIN(track, total > 0 ? MAX(16, track * term.row / total) : track);
}

static int sbthumbtop(void) {
  int track = sbtrack() - sbthumbheight(), max = sbmaxscroll();

  return sbarrow() +
         (max > 0 ? (max - term.scr) * track / max : sbtrack() - sbthumbheight());
}

static int sbx(void) { return borderpx + win.tw; }

static int in_scrollbar(XEvent *e) {
  int x = e->xbutton.x;

  return sbwidth && x >= sbx() && x < sbx() + sbwidth;
}

static void sbsetscroll(int newscr) {
  int diff;

  LIMIT(newscr, 0, sbmaxscroll());
  diff = newscr - term.scr;
  if (!diff)
    return;
  term.scr = newscr;
  selscroll(0, diff);
  tfulldirt();
}

static void sbscrollby(int n) {
  Arg a = {.i = n > 0 ? n : -n};

  if (n > 0)
    kscrollup(&a);
  else if (n < 0)
    kscrolldown(&a);
}

/* 返回 1 表示开始拖滑块，调用方需要 grab pointer */
static int sbbegindrag(XEvent *e) {
  int y = e->xbutton.y - borderpx;
  int arrow = sbarrow(), top = sbthumbtop(), thumbh = sbthumbheight();

  if (!sbwidth || !term.row)
    return 0;
  if (y < arrow) { /* 上箭头：逐行上翻 */
    sbscrollby(3);
    return 0;
  }
  if (y >= arrow + sbtrack()) { /* 下箭头：逐行下翻 */
    sbscrollby(-3);
    return 0;
  }
  if (y >= top && y < top + thumbh) {
    sbgraboffset = y - top; /* 抓在滑块上：不跳动 */
    return 1;
  }
  sbgraboffset = thumbh / 2; /* 点轨道：跳到该处并把滑块居中 */
  sbdragto(e);
  return 1;
}

static void sbdragto(XEvent *e) {
  int y = e->xbutton.y - borderpx - sbarrow() - sbgraboffset;
  int track = sbtrack() - sbthumbheight(), max = sbmaxscroll();

  if (!sbbusy || track <= 0)
    return;
  LIMIT(y, 0, track);
  sbsetscroll(max > 0 ? max - y * max / track : 0);
}

static void xdrawscrollbar(void) {
  int x, arrow, top, thumbh;
  XPoint up[3], down[3];

  if (!sbwidth)
    return;
  x = sbx();
  arrow = sbarrow();
  XftDrawRect(xw.draw, &dc.col[0], x, borderpx, sbwidth, win.th);

  XSetForeground(xw.dpy, dc.gc, dc.col[defaultfg].pixel);
  up[0] = (XPoint){x + 2, borderpx + arrow - 3};
  up[1] = (XPoint){x + sbwidth - 2, borderpx + arrow - 3};
  up[2] = (XPoint){x + sbwidth / 2, borderpx + 3};
  down[0] = (XPoint){x + 2, borderpx + win.th - arrow + 3};
  down[1] = (XPoint){x + sbwidth - 2, borderpx + win.th - arrow + 3};
  down[2] = (XPoint){x + sbwidth / 2, borderpx + win.th - 3};
  XFillPolygon(xw.dpy, xw.buf, dc.gc, up, 3, Convex, CoordModeOrigin);
  XFillPolygon(xw.dpy, xw.buf, dc.gc, down, 3, Convex, CoordModeOrigin);

  thumbh = sbthumbheight();
  top = sbthumbtop();
  XftDrawRect(xw.draw, &dc.col[defaultfg], x + 2, borderpx + top,
              MAX(1, sbwidth - 4), thumbh);
}
