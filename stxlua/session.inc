/* st 内置会话：后台 daemon 持有 PTY，多个 st 窗口通过 Unix socket attach。
 * 由 st.c 在 tty 函数之前包含；不依赖 tmux/dtach/abduco。
 */

#define SES_MAGIC 0x53545331u /* "STS1" */
#define SES_HDRSZ 9u
/* 足够放下旧 daemon 发出的 1 MiB 快照帧，避免客户端卡死 */
#define SES_BUFSZ ((1u << 20) + BUFSIZ)
/* 一条消息必须能放进客户端接收缓冲，否则 ses_parse 永远等不到完整帧 */
#define SES_MAXMSG (SES_BUFSZ - SES_HDRSZ)

enum {
  SES_INPUT = 1,
  SES_OUTPUT = 2,
  SES_RESIZE = 3,
  SES_DETACH = 4,
  SES_EXIT = 5,
  SES_SNAPSHOT = 6
};

#define SES_SNAPCAP (4u << 20)

typedef struct {
  uint32_t magic, len;
  uint8_t type;
} __attribute__((packed)) SesHdr;

typedef struct {
  uint8_t type;
  const char *data;
  size_t len, consumed;
} SesMsg;

typedef struct {
  int fd;
  char buf[SES_BUFSZ];
  size_t len;
} SesClient;

static volatile sig_atomic_t ses_stop;

static void ses_term(int sig) {
  (void)sig;
  ses_stop = 1;
}

static int ses_validname(const char *name) {
  const unsigned char *p = (const unsigned char *)name;

  if (!name || !*name || !strcmp(name, ".") || !strcmp(name, ".."))
    return 0;
  for (; *p; p++)
    if (!(isalnum(*p) || *p == '_' || *p == '-' || *p == '.'))
      return 0;
  return 1;
}

static void ses_mkdirs(const char *path) {
  char buf[PATH_MAX];
  char *p;

  snprintf(buf, sizeof(buf), "%s", path);
  for (p = buf + 1; *p; p++) {
    if (*p != '/')
      continue;
    *p = '\0';
    mkdir(buf, 0700);
    *p = '/';
  }
  mkdir(buf, 0700);
}

static void ses_join(char *out, size_t sz, const char *dir, const char *name,
                     const char *ext) {
  size_t d = strlen(dir), n = strlen(name), e = strlen(ext);

  if (d + n + e + 2 > sz) {
    out[0] = '\0';
    return;
  }
  memcpy(out, dir, d);
  out[d] = '/';
  memcpy(out + d + 1, name, n);
  memcpy(out + d + 1 + n, ext, e);
  out[d + 1 + n + e] = '\0';
}

static void ses_paths(const char *name, char *sock, size_t socksz, char *state,
                      size_t statesz) {
  const char *xdg = getenv("XDG_CONFIG_HOME");
  const char *home = getenv("HOME");
  char dir[PATH_MAX];

  if (xdg && *xdg)
    snprintf(dir, sizeof(dir), "%s/st/sessions", xdg);
  else
    snprintf(dir, sizeof(dir), "%s/.config/st/sessions", home ? home : "/tmp");
  ses_mkdirs(dir);
  ses_join(sock, socksz, dir, name, ".sock");
  ses_join(state, statesz, dir, name, ".state");
}

static void ses_hist_path(const char *name, char *hist, size_t hsz) {
  const char *xdg = getenv("XDG_CONFIG_HOME");
  const char *home = getenv("HOME");
  char dir[PATH_MAX];

  if (xdg && *xdg)
    snprintf(dir, sizeof(dir), "%s/st/sessions", xdg);
  else
    snprintf(dir, sizeof(dir), "%s/.config/st/sessions", home ? home : "/tmp");
  ses_mkdirs(dir);
  ses_join(hist, hsz, dir, name, ".history");
}

static int ses_connectpath(const char *sock) {
  int fd;
  struct sockaddr_un sun;

  if ((fd = socket(AF_UNIX, SOCK_STREAM, 0)) < 0)
    return -1;
  memset(&sun, 0, sizeof(sun));
  sun.sun_family = AF_UNIX;
  if (strlen(sock) >= sizeof(sun.sun_path)) {
    close(fd);
    return -1;
  }
  memcpy(sun.sun_path, sock, strlen(sock) + 1);
  if (connect(fd, (struct sockaddr *)&sun, sizeof(sun)) < 0) {
    close(fd);
    return -1;
  }
  return fd;
}

int session_connect(const char *name) {
  char sock[PATH_MAX], state[PATH_MAX];

  if (!ses_validname(name))
    return -1;
  ses_paths(name, sock, sizeof(sock), state, sizeof(state));
  return ses_connectpath(sock);
}

static int ses_sendall(int fd, const char *p, size_t n) {
  ssize_t w;

  while (n > 0) {
    w = write(fd, p, n);
    if (w < 0) {
      if (errno == EINTR)
        continue;
      return -1;
    }
    p += w;
    n -= w;
  }
  return 0;
}

static void ses_save_history(const char *path, const char *buf, size_t len) {
  int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);

  if (fd < 0)
    return;
  ses_sendall(fd, buf, len);
  close(fd);
}

static size_t ses_load_history(const char *path, char *buf, size_t cap) {
  int fd = open(path, O_RDONLY);
  size_t len = 0;
  ssize_t r;

  if (fd < 0)
    return 0;
  while (len < cap && (r = read(fd, buf + len, cap - len)) > 0)
    len += r;
  close(fd);
  return len;
}

static int ses_sendmsg(int fd, uint8_t type, const char *data, size_t len) {
  char hdr[SES_HDRSZ];
  uint32_t magic = SES_MAGIC, l = len;

  if (len > SES_MAXMSG)
    return -1;
  memcpy(hdr, &magic, 4);
  memcpy(hdr + 4, &l, 4);
  hdr[8] = type;
  if (ses_sendall(fd, hdr, sizeof(hdr)) < 0)
    return -1;
  return len ? ses_sendall(fd, data, len) : 0;
}

/* 从缓冲区取一条完整消息；消费后的搬移由调用方处理 */
static int ses_parse(char *buf, size_t *buflen, SesMsg *out) {
  SesHdr h;

  if (*buflen < SES_HDRSZ)
    return 0;
  memcpy(&h, buf, SES_HDRSZ);
  if (h.magic != SES_MAGIC || h.len > SES_MAXMSG) {
    *buflen = 0;
    return 0;
  }
  if (*buflen < SES_HDRSZ + h.len)
    return 0;
  out->type = h.type;
  out->data = buf + SES_HDRSZ;
  out->len = h.len;
  out->consumed = SES_HDRSZ + h.len;
  return 1;
}

static void ses_load_state(const char *state, char *cwd, size_t csz, char *path,
                           size_t psz);

static void ses_save_state(const char *state, pid_t shell) {
  char link[64], cwd[PATH_MAX] = "", path[PATH_MAX] = "";
  FILE *f;

  snprintf(link, sizeof(link), "/proc/%d/cwd", shell);
  {
    ssize_t n = readlink(link, cwd, sizeof(cwd) - 1);

    if (n >= 0)
      cwd[n] = '\0';
    else {
      ses_load_state(state, cwd, sizeof(cwd), path, sizeof(path));
      if (!*cwd)
        cwd[0] = '/';
    }
  }
  if (!(f = fopen(state, "w")))
    return;
  fprintf(f, "CWD=%s\nPATH=%s\nHOME=%s\nSHELL=%s\nPID=%d\nTIME=%ld\n",
          cwd, getenv("PATH") ? getenv("PATH") : "",
          getenv("HOME") ? getenv("HOME") : "",
          getenv("SHELL") ? getenv("SHELL") : "", (int)shell,
          (long)time(NULL));
  fclose(f);
}

static void ses_load_state(const char *state, char *cwd, size_t csz, char *path,
                           size_t psz) {
  char line[PATH_MAX * 2];
  FILE *f;

  cwd[0] = path[0] = '\0';
  if (!(f = fopen(state, "r")))
    return;
  while (fgets(line, sizeof(line), f)) {
    line[strcspn(line, "\n")] = '\0';
    if (!strncmp(line, "CWD=", 4)) {
      strncpy(cwd, line + 4, csz - 1);
      cwd[csz - 1] = '\0';
    } else if (!strncmp(line, "PATH=", 5)) {
      strncpy(path, line + 5, psz - 1);
      path[psz - 1] = '\0';
    }
  }
  fclose(f);
}

static void ses_broadcast(SesClient *cl, int ncl, uint8_t type,
                          const char *data, size_t len) {
  int i;

  for (i = 0; i < ncl; i++)
    if (cl[i].fd >= 0 && ses_sendmsg(cl[i].fd, type, data, len) < 0) {
      close(cl[i].fd);
      cl[i].fd = -1;
    }
}

static void ses_server(int lfd, const char *name, char *cmd, char **args,
                       int col, int row) {
  char sock[PATH_MAX], state[PATH_MAX], hist[PATH_MAX];
  char cwd[PATH_MAX], path[PATH_MAX];
  static char snap[SES_SNAPCAP];
  size_t snaplen = 0, off;
  SesClient *cl = NULL;
  int ncl = 0, cap = 0, m, s, i, maxfd, running = 1;
  pid_t shell;
  struct winsize ws;

  signal(SIGPIPE, SIG_IGN);
  signal(SIGTERM, ses_term);
  ses_paths(name, sock, sizeof(sock), state, sizeof(state));
  ses_hist_path(name, hist, sizeof(hist));
  snaplen = ses_load_history(hist, snap, SES_SNAPCAP);
  ses_load_state(state, cwd, sizeof(cwd), path, sizeof(path));
  if (openpty(&m, &s, NULL, NULL, NULL) < 0) {
    unlink(sock);
    _exit(1);
  }

  switch (shell = fork()) {
  case 0:
    close(m);
    setsid();
    dup2(s, 0);
    dup2(s, 1);
    dup2(s, 2);
    if (s > 2)
      close(s);
    ioctl(0, TIOCSCTTY, NULL);
    if (*cwd && chdir(cwd) == 0 && *path)
      setenv("PATH", path, 1);
    execsh(cmd, args);
    _exit(127);
  case -1:
    _exit(1);
  }
  close(s);
  ses_save_state(state, shell);

  memset(&ws, 0, sizeof(ws));
  ws.ws_col = col;
  ws.ws_row = row;
  ioctl(m, TIOCSWINSZ, &ws);

  while (running && !ses_stop) {
    fd_set rfd;
    ssize_t r;
    SesMsg msg;

    FD_ZERO(&rfd);
    FD_SET(lfd, &rfd);
    FD_SET(m, &rfd);
    maxfd = lfd > m ? lfd : m;
    for (i = 0; i < ncl; i++)
      if (cl[i].fd >= 0) {
        FD_SET(cl[i].fd, &rfd);
        if (cl[i].fd > maxfd)
          maxfd = cl[i].fd;
      }
    {
      struct timeval tv = {1, 0};

      if (select(maxfd + 1, &rfd, NULL, NULL, &tv) < 0) {
        if (errno == EINTR)
          continue;
        break;
      }
    }

    if (FD_ISSET(lfd, &rfd)) {
      int fd = accept(lfd, NULL, NULL);

      if (fd >= 0) {
        if (ncl == cap) {
          cap = cap ? cap * 2 : 8;
          cl = xrealloc(cl, cap * sizeof(SesClient));
        }
        cl[ncl].fd = fd;
        cl[ncl].len = 0;
        ncl++;
        /* 先把已有输出灌给新客户端，恢复屏幕和滚动历史 */
        for (off = 0; off < snaplen; off += SES_MAXMSG) {
          size_t chunk = MIN((size_t)SES_MAXMSG, snaplen - off);

          if (ses_sendmsg(fd, SES_SNAPSHOT, snap + off, chunk) < 0) {
            close(fd);
            cl[ncl - 1].fd = -1;
            break;
          }
        }
      }
    }

    if (FD_ISSET(m, &rfd)) {
      char buf[SES_BUFSZ];

      r = read(m, buf, sizeof(buf));
      if (r <= 0)
        break;
      if (snaplen + r <= SES_SNAPCAP) {
        memcpy(snap + snaplen, buf, r);
        snaplen += r;
      } else {
        size_t drop = snaplen + r - SES_SNAPCAP;

        memmove(snap, snap + drop, snaplen - drop);
        snaplen -= drop;
        memcpy(snap + snaplen, buf, r);
        snaplen += r;
      }
      ses_broadcast(cl, ncl, SES_OUTPUT, buf, r);
    }

    for (i = 0; i < ncl; i++) {
      if (cl[i].fd < 0 || !FD_ISSET(cl[i].fd, &rfd))
        continue;
      r = read(cl[i].fd, cl[i].buf + cl[i].len, SES_BUFSZ - cl[i].len);
      if (r <= 0) {
        close(cl[i].fd);
        cl[i].fd = -1;
        ses_save_state(state, shell);
        ses_save_history(hist, snap, snaplen);
        continue;
      }
      cl[i].len += r;
      while (ses_parse(cl[i].buf, &cl[i].len, &msg)) {
        if (msg.type == SES_INPUT)
          ses_sendall(m, msg.data, msg.len);
        else if (msg.type == SES_RESIZE && msg.len >= 4) {
          uint16_t coln, rown;

          memcpy(&coln, msg.data, 2);
          memcpy(&rown, msg.data + 2, 2);
          memset(&ws, 0, sizeof(ws));
          ws.ws_col = coln;
          ws.ws_row = rown;
          ioctl(m, TIOCSWINSZ, &ws);
        }
        memmove(cl[i].buf, cl[i].buf + msg.consumed, cl[i].len - msg.consumed);
        cl[i].len -= msg.consumed;
      }
    }

    if (waitpid(shell, NULL, WNOHANG) == shell)
      running = 0;
  }

  ses_broadcast(cl, ncl, SES_EXIT, NULL, 0);
  for (i = 0; i < ncl; i++)
    if (cl[i].fd >= 0)
      close(cl[i].fd);
  free(cl);
  ses_save_state(state, shell);
  ses_save_history(hist, snap, snaplen);
  unlink(sock);
  _exit(0);
}

static int ses_spawn(const char *name, char *cmd, char **args, int col,
                     int row, int attach) {
  char sock[PATH_MAX], state[PATH_MAX];
  struct sockaddr_un sun;
  int lfd, fd;
  pid_t p;

  if (!ses_validname(name))
    die("invalid session name: %s\n", name);
  ses_paths(name, sock, sizeof(sock), state, sizeof(state));
  unlink(sock);

  if ((lfd = socket(AF_UNIX, SOCK_STREAM, 0)) < 0)
    die("session socket failed: %s\n", strerror(errno));
  memset(&sun, 0, sizeof(sun));
  sun.sun_family = AF_UNIX;
  if (strlen(sock) >= sizeof(sun.sun_path))
    die("session socket path too long: %s\n", sock);
  memcpy(sun.sun_path, sock, strlen(sock) + 1);
  if (bind(lfd, (struct sockaddr *)&sun, sizeof(sun)) < 0)
    die("session bind %s failed: %s\n", sock, strerror(errno));
  listen(lfd, 16);

  if ((p = fork()) < 0)
    die("session fork failed: %s\n", strerror(errno));
  if (p == 0) {
    setsid();
    close(0);
    close(1);
    ses_server(lfd, name, cmd, args, col, row);
    _exit(0);
  }

  close(lfd);
  if (!attach)
    return -1;
  if ((fd = ses_connectpath(sock)) < 0)
    die("could not attach to new session %s: %s\n", name, strerror(errno));
  return fd;
}

int session_start(const char *name, char *cmd, char **args, int col, int row) {
  return ses_spawn(name, cmd, args, col, row, 1);
}

void session_ensure(const char *name) {
  char sock[PATH_MAX], state[PATH_MAX];
  int fd;

  if (!ses_validname(name))
    die("invalid session name: %s\n", name);
  ses_paths(name, sock, sizeof(sock), state, sizeof(state));
  if ((fd = ses_connectpath(sock)) >= 0) {
    close(fd);
    printf("session %s already running\n", name);
    return;
  }
  ses_spawn(name, NULL, NULL, 80, 24, 0);
  printf("started session %s\n", name);
}

size_t session_read(void) {
  static char buf[SES_BUFSZ];
  static size_t buflen = 0;
  ssize_t r;
  SesMsg msg;

  r = read(cmdfd, buf + buflen, SES_BUFSZ - buflen);
  if (r == 0)
    exit(0);
  if (r < 0) {
    if (errno == EINTR)
      return 0;
    die("session read failed: %s\n", strerror(errno));
  }
  buflen += r;
  while (ses_parse(buf, &buflen, &msg)) {
    if (msg.type == SES_OUTPUT || msg.type == SES_SNAPSHOT)
      twrite(msg.data, msg.len, 0);
    else if (msg.type == SES_EXIT)
      exit(0);
    memmove(buf, buf + msg.consumed, buflen - msg.consumed);
    buflen -= msg.consumed;
  }
  return r;
}

void session_write(const char *s, size_t n) {
  if (ses_sendmsg(cmdfd, SES_INPUT, s, n) < 0)
    exit(0);
}

void session_resize(int tw, int th) {
  char payload[4];
  uint16_t coln = term.col, rown = term.row;

  (void)tw;
  (void)th;
  memcpy(payload, &coln, 2);
  memcpy(payload + 2, &rown, 2);
  ses_sendmsg(cmdfd, SES_RESIZE, payload, sizeof(payload));
}

void session_detach(void) { close(cmdfd); }

void session_close(const Arg *arg) {
  (void)arg;
  if (session_mode)
    session_detach();
  exit(0);
}

void session_list(void) {
  char dir[PATH_MAX], sock[PATH_MAX], cwd[PATH_MAX] = "";
  const char *xdg = getenv("XDG_CONFIG_HOME");
  const char *home = getenv("HOME");
  DIR *d;
  struct dirent *de;
  struct stat st;
  size_t n;

  if (xdg && *xdg)
    snprintf(dir, sizeof(dir), "%s/st/sessions", xdg);
  else
    snprintf(dir, sizeof(dir), "%s/.config/st/sessions", home ? home : "/tmp");
  if (!(d = opendir(dir))) {
    printf("no sessions in %s\n", dir);
    return;
  }
  while ((de = readdir(d))) {
    char base[NAME_MAX], wd[PATH_MAX] = "", path[PATH_MAX] = "";
    int fd;

    n = strlen(de->d_name);
    if (n <= 6 || strcmp(de->d_name + n - 6, ".state"))
      continue;
    n -= 6;
    if (n >= sizeof(base))
      continue;
    memcpy(base, de->d_name, n);
    base[n] = '\0';
    ses_join(sock, sizeof(sock), dir, base, ".sock");
    ses_join(cwd, sizeof(cwd), dir, de->d_name, "");
    ses_load_state(cwd, wd, sizeof(wd), path, sizeof(path));
    fd = ses_connectpath(sock);
    if (fd >= 0)
      close(fd);
    printf("%-24s %-8s %s\n", base, fd >= 0 ? "LIVE" : "SAVED", wd);
    if (!stat(cwd, &st))
      printf("    updated %s", ctime(&st.st_mtime));
  }
  closedir(d);
}

static pid_t ses_load_pid(const char *state) {
  char line[512];
  FILE *f = fopen(state, "r");
  pid_t pid = -1;

  if (!f)
    return -1;
  while (fgets(line, sizeof(line), f))
    if (!strncmp(line, "PID=", 4)) {
      pid = atoi(line + 4);
      break;
    }
  fclose(f);
  return pid;
}

void session_kill(const char *name) {
  char sock[PATH_MAX], state[PATH_MAX];
  pid_t pid;

  if (!ses_validname(name))
    die("invalid session name: %s\n", name);
  ses_paths(name, sock, sizeof(sock), state, sizeof(state));
  pid = ses_load_pid(state);
  if (pid > 0 && kill(pid, SIGTERM) == 0)
    printf("killed session %s (pid %d)\n", name, (int)pid);
  else
    printf("session %s was not running\n", name);
  unlink(sock);
}

void session_clear(const char *name) {
  char sock[PATH_MAX], state[PATH_MAX], hist[PATH_MAX];
  pid_t pid;

  if (!ses_validname(name))
    die("invalid session name: %s\n", name);
  ses_paths(name, sock, sizeof(sock), state, sizeof(state));
  ses_hist_path(name, hist, sizeof(hist));
  pid = ses_load_pid(state);
  if (pid > 0)
    kill(pid, SIGTERM);
  unlink(sock);
  unlink(state);
  unlink(hist);
  printf("cleared session %s\n", name);
}
