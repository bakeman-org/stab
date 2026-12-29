/* 把当前屏幕 + 滚动历史写成 UTF-8 行，喂给外部脚本 */
static void write_history(int fd) {
  char buf[UTF_SIZ];
  void (*oldsigpipe)(int);
  Glyph *bp, *end;
  int lastpos, n, newline;

  /* 子进程可能先退出，先忽略 SIGPIPE */
  oldsigpipe = signal(SIGPIPE, SIG_IGN);
  newline = 0;
  for (n = 0; n <= HISTSIZE + 2; n++) {
    bp = TLINE_HIST(n);
    lastpos = MIN(tlinehistlen(n) + 1, term.col) - 1;
    if (lastpos < 0)
      break;
    if (lastpos == 0)
      continue;
    end = &bp[lastpos + 1];
    for (; bp < end; ++bp)
      if (xwrite(fd, buf, utf8encode(bp->u, buf)) < 0)
        break;
    if ((newline = TLINE_HIST(n)[lastpos].mode & ATTR_WRAP))
      continue;
    if (xwrite(fd, "\n", 1) < 0)
      break;
    newline = 0;
  }
  if (newline)
    (void)xwrite(fd, "\n", 1);
  signal(SIGPIPE, oldsigpipe);
}

/* 把屏幕历史喂给一个已经准备好的子进程，cmd[0] 是要 exec 的程序 */
static void extpipe_argv(char **cmd) {
  int to[2];

  if (!cmd || !cmd[0])
    return;

  if (pipe(to) == -1)
    return;

  switch (fork()) {
  case -1:
    close(to[0]);
    close(to[1]);
    return;
  case 0:
    dup2(to[0], STDIN_FILENO);
    close(to[0]);
    close(to[1]);
    execvp(cmd[0], cmd);
    fprintf(stderr, "st: execvp %s\n", cmd[0]);
    perror("failed");
    exit(0);
  }

  close(to[0]);
  write_history(to[1]);
  close(to[1]);
}

/* C 里用的入口：argv 数组 */
void externalpipe(const Arg *arg) { extpipe_argv((char **)arg->v); }

/* Lua 里用的入口：屏幕历史通过 /bin/sh -c 交给脚本 */
void extpipe_cmd(const Arg *arg) {
  char *cmd[] = {"/bin/sh", "-c", (char *)arg->s, NULL};

  if (!arg->s)
    return;
  extpipe_argv(cmd);
}

/* 一行字形转成去首尾空白的 UTF-8，便于和脚本选中的行比较 */
static void line_text(Line bp, int len, char *out, size_t outsz) {
  int i, start = 0;
  size_t used = 0;

  while (len > 0 && bp[len - 1].u == ' ')
    len--;
  while (start < len && (bp[start].u == ' ' || bp[start].u == '\t'))
    start++;
  for (i = start; i < len; i++) {
    char enc[UTF_SIZ];
    size_t n = utf8encode(bp[i].u, enc);

    if (used + n >= outsz)
      break;
    memcpy(out + used, enc, n);
    used += n;
  }
  out[used] = '\0';
}

/* 屏幕历史 -> 选择器脚本 -> 读回选中行 -> 滚到那一行 */
static void find_screen(const Arg *arg) {
  int to[2], from[2], scr, found = -1;
  pid_t p;
  char chosen[1024] = {0};
  const char *needle;
  size_t used = 0, bufsz;
  ssize_t r;
  char *line;

  if (!arg->s)
    return;
  if (pipe(to) == -1)
    return;
  if (pipe(from) == -1) {
    close(to[0]);
    close(to[1]);
    return;
  }
  if ((p = fork()) < 0) {
    close(to[0]);
    close(to[1]);
    close(from[0]);
    close(from[1]);
    return;
  }
  if (p == 0) {
    dup2(to[0], STDIN_FILENO);
    dup2(from[1], STDOUT_FILENO);
    close(to[0]);
    close(to[1]);
    close(from[0]);
    close(from[1]);
    execl("/bin/sh", "sh", "-c", arg->s, (char *)NULL);
    _exit(127);
  }

  close(to[0]);
  close(from[1]);
  write_history(to[1]);
  close(to[1]);
  while (used < sizeof(chosen) - 1 &&
         (r = read(from[0], chosen + used, sizeof(chosen) - 1 - used)) > 0)
    used += r;
  chosen[used] = '\0';
  close(from[0]);
  waitpid(p, NULL, 0);

  while (used > 0 && isspace((unsigned char)chosen[used - 1]))
    chosen[--used] = '\0';
  needle = chosen;
  while (*needle == ' ' || *needle == '\t')
    needle++;
  if (!*needle)
    return;

  bufsz = (size_t)(term.col + 1) * UTF_SIZ;
  line = xmalloc(bufsz);
  for (scr = 0; scr <= MIN(histused, HISTSIZE); scr++) {
    int slot = (term.histi - scr + 1 + HISTSIZE) % HISTSIZE;
    int len = scr ? tlinehistlen(slot) : term.col;

    line_text(scr ? term.hist[slot] : term.line[0], len, line, bufsz);
    if (!strcmp(line, needle) || strstr(line, needle)) {
      found = scr;
      break;
    }
  }
  free(line);

  if (found >= 0 && found != term.scr) {
    int diff = found - term.scr;

    term.scr = found;
    selscroll(0, diff);
    tfulldirt();
  }
}

/* 通用外部命令：不喂输入，后台跑，stdin/stdout/stderr 全丢给 /dev/null */
void spawn_cmd(const Arg *arg) {
  pid_t p;

  if (!arg->s)
    return;

  if ((p = fork()) < 0)
    return;
  if (p == 0) {
    int fd;
    setsid();
    if (fork() != 0)
      _exit(0);
    if ((fd = open("/dev/null", O_RDWR)) >= 0) {
      /* stderr 留给启动 st 的那个终端，脚本报错才看得见 */
      dup2(fd, STDIN_FILENO);
      dup2(fd, STDOUT_FILENO);
      if (fd > STDERR_FILENO)
        close(fd);
    }
    execl("/bin/sh", "sh", "-c", arg->s, (char *)NULL);
    _exit(1);
  }
  /* 回收中间那层子进程，避免留僵尸 */
  waitpid(p, NULL, 0);
}

