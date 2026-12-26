/* A control: one file "f" of 300,000 bytes 'h' on libfuse 3's low level. */
#define FUSE_USE_VERSION 35
#include <fuse_lowlevel.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#define SIZE 300000
static char data[SIZE];
static void fill(fuse_ino_t ino, struct fuse_darwin_attr *a)
{
    memset(a, 0, sizeof(*a));
    a->ino = ino; a->uid = getuid(); a->gid = getgid();
    a->mode = ino == 1 ? S_IFDIR | 0755 : S_IFREG | 0644;
    a->nlink = ino == 1 ? 2 : 1; a->size = ino == 1 ? 0 : SIZE;
}
static void lookup(fuse_req_t r, fuse_ino_t p, const char *n)
{
    struct fuse_darwin_entry_param e;
    if (p != 1 || strcmp(n, "f")) { fuse_reply_err(r, ENOENT); return; }
    memset(&e, 0, sizeof(e)); e.ino = 2; e.attr_timeout = e.entry_timeout = 1;
    fill(2, &e.attr); fuse_reply_entry(r, &e);
}
static void ga(fuse_req_t r, fuse_ino_t i, struct fuse_file_info *f)
{ struct fuse_darwin_attr a; (void) f; fill(i, &a); fuse_reply_attr(r, &a, 1.0); }
static void op(fuse_req_t r, fuse_ino_t i, struct fuse_file_info *f) { (void) i; fuse_reply_open(r, f); }
static void rd(fuse_req_t r, fuse_ino_t i, size_t n, off_t o, struct fuse_file_info *f)
{
    (void) i; (void) f;
    if (o >= SIZE) { fuse_reply_buf(r, NULL, 0); return; }
    if (o + (off_t) n > SIZE) n = (size_t)(SIZE - o);
    int rc = fuse_reply_buf(r, data + o, n);
    fprintf(stderr, "control read %lld+%zu rc=%d\n", (long long) o, n, rc);
}
static const struct fuse_lowlevel_ops ops = { .lookup = lookup, .getattr = ga, .open = op, .read = rd };
int main(int c, char **v)
{
    struct fuse_args args = FUSE_ARGS_INIT(c - 1, v);
    struct fuse_session *se;
    memset(data, 'h', SIZE);
    se = fuse_session_new(&args, &ops, sizeof(ops), NULL);
    if (!se || fuse_session_mount(se, v[c - 1])) return 1;
    return fuse_session_loop(se);
}
