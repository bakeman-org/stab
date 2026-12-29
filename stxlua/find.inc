/* ---------------- VSCode 风格的查找栏 ---------------- */

static Rune findlower(Rune u) { return (u >= 'A' && u <= 'Z') ? u + 32 : u; }

static void find_getline(int scr, int row, Line *bp, int *len) {
  if (scr > 0) {
    int slot = (term.histi - scr + 1 + HISTSIZE) % HISTSIZE;

    *bp = term.hist[slot];
    *len = tlinehistlen(slot);
  } else {
    *bp = term.line[row];
    *len = term.col;
    while (*len > 0 && (*bp)[*len - 1].u == ' ')
      --*len;
  }
}

static void find_add(int scr, int row, int col, int len) {
  if (find_nmatches == find_cap) {
    find_cap = find_cap ? find_cap * 2 : 64;
    find_matches = xrealloc(find_matches, find_cap * sizeof(FindMatch));
  }
  find_matches[find_nmatches++] = (FindMatch){scr, row, col, len};
}

static void find_recompute(void) {
  Rune q[128];
  size_t qlen = 0, i, n;
  int scr, row;

  find_nmatches = 0;
  for (i = 0; find_query[i]; i += n) {
    if (qlen == LEN(q))
      break;
    n = utf8decode(find_query + i, &q[qlen], strlen(find_query + i));
    if (!n)
      break;
    q[qlen] = findlower(q[qlen]);
    qlen++;
  }
  if (!qlen)
    goto done;

  /* 从最老的历史扫到最新，再扫当前屏幕 */
  for (scr = MIN(histused, HISTSIZE); scr >= 1; scr--) {
    Line bp;
    int len, c, k;

    find_getline(scr, 0, &bp, &len);
    for (c = 0; c + (int)qlen <= len && find_nmatches < 8192; c++) {
      for (k = 0; k < (int)qlen; k++)
        if (findlower(bp[c + k].u) != q[k])
          break;
      if (k == (int)qlen)
        find_add(scr, 0, c, qlen);
    }
  }
  for (row = 0; row < term.row; row++) {
    Line bp;
    int len, c, k;

    find_getline(0, row, &bp, &len);
    for (c = 0; c + (int)qlen <= len && find_nmatches < 8192; c++) {
      for (k = 0; k < (int)qlen; k++)
        if (findlower(bp[c + k].u) != q[k])
          break;
      if (k == (int)qlen)
        find_add(0, row, c, qlen);
    }
  }

done:
  /* 从当前视口附近开始，Enter 就是 next */
  find_cur = 0;
  for (i = 0; i < find_nmatches; i++)
    if (find_matches[i].scr >= term.scr) {
      find_cur = i;
      break;
    }
  tfulldirt();
}

static void find_move(int dir) {
  FindMatch *m;
  int diff;

  if (!find_nmatches)
    return;
  find_cur = (find_cur + dir + (int)find_nmatches) % find_nmatches;
  m = &find_matches[find_cur];
  if (m->scr > 0) {
    diff = m->scr - term.scr;
    term.scr = m->scr;
    selscroll(0, diff);
  } else {
    term.scr = 0;
  }
  tfulldirt();
}

static void find_first(void) {
  if (!find_nmatches)
    return;
  find_cur = 0;
  find_move(0);
}

static void find_last(void) {
  if (!find_nmatches)
    return;
  find_cur = (int)find_nmatches - 1;
  find_move(0);
}

static void find_toggle(const Arg *arg) {
  (void)arg;
  find_active = !find_active;
  if (!find_active) {
    find_nmatches = 0;
    find_query[0] = '\0';
    if (find_hl)
      memset(find_hl, 0, find_hl_sz);
  } else {
    find_query[0] = '\0';
    find_recompute();
  }
  tfulldirt();
}

static int findkey(XKeyEvent *e, KeySym ksym, char *buf, int len) {
  size_t n;

  if (ksym == XK_Escape || (ksym == XK_g && (e->state & Mod1Mask))) {
    find_toggle(NULL);
    return 1;
  }
  if (ksym == XK_BackSpace || ksym == XK_Delete) {
    n = strlen(find_query);
    if (n)
      find_query[n - 1] = '\0';
    find_recompute();
    return 1;
  }
  if (ksym == XK_Return) {
    find_move(e->state & ShiftMask ? -1 : 1);
    return 1;
  }
  if (ksym == XK_Home) {
    find_first();
    return 1;
  }
  if (ksym == XK_End) {
    find_last();
    return 1;
  }
  if ((e->state & (Mod1Mask | ControlMask)) &&
      (ksym == XK_n || ksym == XK_j)) {
    find_move(1);
    return 1;
  }
  if ((e->state & (Mod1Mask | ControlMask)) &&
      (ksym == XK_p || ksym == XK_k)) {
    find_move(-1);
    return 1;
  }
  if (len > 0 && !(e->state & (Mod1Mask | ControlMask | ShiftMask))) {
    n = strlen(find_query);
    if (n + len < sizeof(find_query)) {
      memcpy(find_query + n, buf, len);
      find_query[n + len] = '\0';
      find_recompute();
    }
  }
  return 1; /* 查找栏打开时吞掉所有按键 */
}

static void find_build_hl(void) {
  size_t cells;
  size_t i;

  if (!find_active) {
    if (find_hl)
      memset(find_hl, 0, find_hl_sz);
    return;
  }
  find_hl_cols = term.col;
  cells = (size_t)term.col * term.row;
  if (find_hl_sz < cells) {
    free(find_hl);
    find_hl = xmalloc(cells);
    find_hl_sz = cells;
  }
  memset(find_hl, 0, cells);
  for (i = 0; i < find_nmatches; i++) {
    FindMatch *m = &find_matches[i];
    int y = m->scr > 0 ? term.scr - m->scr : term.scr + m->row;
    int x;

    if (y < 0 || y >= term.row)
      continue;
    for (x = m->col; x < m->col + m->len && x < term.col; x++)
      find_hl[y * term.col + x] = i == (size_t)find_cur ? 2 : 1;
  }
}

static void xdrawfindbar(void) {
  static const char *labels[] = {"|<", "<", ">", ">|"};
  int cols, x, y, bw, i, bx;
  size_t maxbytes;
  char text[512];

  fb_x = fb_cols = fb_w = 0;
  if (!find_active || !term.col || !term.row || term.col < 12)
    return;
  cols = MIN(term.col, 64);
  x = borderpx + (term.col - cols) * win.cw;
  y = borderpx;
  bw = 2 * win.cw; /* 每个按钮两格宽，容易看清/点中 */
  fb_x = x;
  fb_cols = cols;
  fb_w = cols * win.cw;

  XftDrawRect(xw.draw, &dc.col[0], x, y, fb_w, win.ch);
  XftDrawRect(xw.draw, &dc.col[3], x, y, fb_w, 1);
  XftDrawRect(xw.draw, &dc.col[3], x, y + win.ch - 1, fb_w, 1);
  snprintf(text, sizeof(text), "Find:%s  %d/%d", find_query,
           find_nmatches ? find_cur + 1 : 0, (int)find_nmatches);
  maxbytes = (size_t)(cols - 8) * 2;
  if (maxbytes >= sizeof(text))
    maxbytes = sizeof(text) - 1;
  text[maxbytes] = '\0';
  XftDrawStringUtf8(xw.draw, &dc.col[7], dc.font.match, x + 4,
                    y + dc.font.ascent, (XftChar8 *)text, strlen(text));

  for (i = 0; i < 4; i++) {
    bx = x + (cols - 8 + i * 2) * win.cw;
    XftDrawRect(xw.draw, &dc.col[3], bx, y + 2, bw - 2, win.ch - 4);
    XftDrawStringUtf8(xw.draw, &dc.col[0], dc.font.match, bx + 4,
                      y + dc.font.ascent, (XftChar8 *)labels[i], 2);
  }
}

static int in_findbar(XEvent *e) {
  int x = e->xbutton.x, y = e->xbutton.y;

  return find_active && fb_w > 0 && y >= borderpx && y < borderpx + win.ch &&
         x >= fb_x && x < fb_x + fb_w;
}

