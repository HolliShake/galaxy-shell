/*
 * syspoll.c — asynchronous system queries (Common/).
 *
 * Runs a shell command in a detached child and captures its stdout
 * without ever blocking the shell's event loop: the read end of a
 * pipe is watched by the main select() (syspoll_fill_fds /
 * syspoll_dispatch), and once the child exits and the pipe closes
 * (EOF), the accumulated output is handed to the caller's callback
 * and the poll slot is freed.
 *
 * Used by the panel's audio applet (volume queries through pactl /
 * amixer) so a slow or missing helper can never stall an animation
 * frame.  Children are reaped automatically: SIGCHLD is SIG_IGN (see
 * util.c), and the intermediate fork of spawn()-style double forking
 * is avoided here because the pipe's EOF already tells us the child
 * is done writing.
 *
 * Every poll has a 8 KiB cap on captured output; longer output is
 * truncated, which is plenty for the one-line facts the applets need.
 */
#include "galaxy/galaxy.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/wait.h>

#define SYSPOLL_MAX   8        /* concurrent polls (panel uses ~1)   */
#define SYSPOLL_CAP   8192     /* captured output cap               */

typedef struct {
    int   fd;                  /* read end; -1 = slot unused         */
    char  buf[SYSPOLL_CAP];
    size_t len;
    SyspollDone cb;            /* completion callback (may be null)  */
    void *user;                /* its user pointer                   */
} Syspoll;

static Syspoll s_polls[SYSPOLL_MAX];
static bool s_polls_initialized;

static void syspoll_init_slots(void)
{
    if (s_polls_initialized)
        return;
    for (int i = 0; i < SYSPOLL_MAX; i++)
        s_polls[i].fd = -1;
    s_polls_initialized = true;
}

/*
 * syspoll_start() — launch <cmd> via /bin/sh -c and call <cb> with its
 * complete stdout once it exits.  Returns true if the child was
 * launched; false (caller may retry later) when fork or pipe setup
 * failed or every slot is busy.  The child is fully detached: it
 * inherits nothing but the pipe write end as stdout/stderr-redirect
 * is NOT taken (stderr stays ours, so helper error spam lands in the
 * shell log where it can be diagnosed).
 */
bool syspoll_start(const char *cmd, SyspollDone cb, void *user)
{
    if (!cmd || !*cmd)
        return false;
    syspoll_init_slots();

    int slot = -1;
    for (int i = 0; i < SYSPOLL_MAX; i++)
        if (s_polls[i].fd < 0) {
            slot = i;
            break;
        }
    if (slot < 0)
        return false;                        /* all slots busy: skip this round */

    int fds[2];
    if (pipe(fds) != 0)
        return false;

    long fl = fcntl(fds[0], F_GETFL);
    if (fl >= 0)
        fcntl(fds[0], F_SETFL, fl | O_NONBLOCK);   /* never block reads */

    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return false;
    }
    if (pid == 0) {                           /* the child: run the query */
        close(fds[0]);                        /* read end is the parent's */
        if (fds[1] != STDOUT_FILENO) {
            dup2(fds[1], STDOUT_FILENO);
            close(fds[1]);
        }
        execl("/bin/sh", "sh", "-c", cmd, (char *)nullptr);
        _exit(127);                           /* exec failed */
    }

    close(fds[1]);                            /* parent keeps only reading */
    Syspoll *p = &s_polls[slot];
    p->fd = fds[0];
    p->len = 0;
    p->buf[0] = '\0';
    p->cb = cb;
    p->user = user;
    return true;
}

/*
 * syspoll_fill_fds() — add every watched pipe to <set> and return the
 * highest fd in it (the main loop's select() needs both).
 */
int syspoll_fill_fds(fd_set *set)
{
    syspoll_init_slots();
    int max = -1;
    for (int i = 0; i < SYSPOLL_MAX; i++)
        if (s_polls[i].fd >= 0) {
            FD_SET(s_polls[i].fd, set);
            if (s_polls[i].fd > max)
                max = s_polls[i].fd;
        }
    return max;
}

/*
 * syspoll_dispatch() — drain every readable pipe.  A read of 0 bytes
 * is EOF: the child finished, so NUL-terminate the buffer, hand the
 * output to the callback and free the slot.  EAGAIN just means the
 * child is still thinking; it is retried on the next readable pass.
 */
void syspoll_dispatch(fd_set *set)
{
    for (int i = 0; i < SYSPOLL_MAX; i++) {
        Syspoll *p = &s_polls[i];
        if (p->fd < 0 || !FD_ISSET(p->fd, set))
            continue;
        for (;;) {
            char chunk[512];
            ssize_t n = read(p->fd, chunk, sizeof chunk);
            if (n > 0) {
                size_t room = SYSPOLL_CAP - 1 - p->len;
                if ((size_t)n > room)
                    n = (ssize_t)room;        /* truncate, never overflow */
                if (n > 0) {
                    memcpy(p->buf + p->len, chunk, (size_t)n);
                    p->len += (size_t)n;
                    p->buf[p->len] = '\0';
                }
                continue;                     /* drain until EAGAIN/EOF */
            }
            if (n == 0) {                     /* EOF: deliver */
                close(p->fd);
                p->fd = -1;
                if (p->cb)
                    p->cb(p->user, p->buf);
                break;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                break;                        /* more coming later */
            /* EBADF & friends: the child died weirdly; drop the poll */
            close(p->fd);
            p->fd = -1;
            break;
        }
    }
}

/*
 * syspoll_shutdown() — abort every in-flight poll at shell exit.
 * Their children keep running detached and their output is dropped.
 */
void syspoll_shutdown(void)
{
    syspoll_init_slots();
    for (int i = 0; i < SYSPOLL_MAX; i++)
        if (s_polls[i].fd >= 0) {
            close(s_polls[i].fd);
            s_polls[i].fd = -1;
        }
}
