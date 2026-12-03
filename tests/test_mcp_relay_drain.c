/* Summary: Check final stdout delivery on a relay socket error.
 * Purpose: Supply deterministic poll events without a network trigger.
 */
#define main relay_program_main
#include "../src/mcp_relay.c" /* relay, pollfd, pipe I/O declarations */
#undef main
#undef NDEBUG
#include <assert.h> /* assert */

static unsigned step;
static int buffered, source_write;
static const char first[] = "first";
static const char final[] = "final";

/* Purpose: Report a socket error with readable bytes, then permit stdout.
 * Args: p is the relay poll set; count and timeout are its poll arguments.
 * Rets: Number of descriptors with reported events.
 */
int __wrap_poll(struct pollfd *p, nfds_t count, int timeout)
{
    (void)timeout;
    assert(count == 3);
    if (buffered && step == 0) {
        ++step;
        assert(write(source_write, first, sizeof(first)) == sizeof(first));
        p[0].revents = POLLIN;
        p[2].revents = POLLIN;
        return 2;
    }
    if (step == (unsigned)buffered) {
        ++step;
        assert(p[2].fd >= 0);
        assert(write(source_write, final, sizeof(final)) == sizeof(final));
        assert(close(source_write) == 0);
        p[2].revents = POLLIN | POLLERR;
        if (buffered)
            p[2].revents |= POLLOUT;
        return 1;
    }
    assert(step < (unsigned)buffered + 4);
    ++step;
    assert(p[1].fd == STDOUT_FILENO);
    assert(p[2].fd < 0); /* A sticky error must not wake a blocked drain. */
    p[1].revents = POLLOUT;
    return 1;
}

/* Purpose: Check the exact bytes written before a failure return.
 * Args: pending requests a buffered chunk and a pending upstream write.
 * Rets: None; assertions report a test failure.
 */
static void check_drain(int pending)
{
    int src[2], out[2], in[2];
    assert(pipe2(src, O_NONBLOCK) == 0);
    assert(pipe(out) == 0 && pipe(in) == 0);
    assert(dup2(in[0], STDIN_FILENO) == STDIN_FILENO);
    assert(dup2(out[1], STDOUT_FILENO) == STDOUT_FILENO);
    assert(write(in[1], "x", 1) == 1);
    assert(close(out[1]) == 0);
    buffered = pending;
    source_write = src[1];
    step = 0;
    int result = relay(src[0]);
    assert(close(STDOUT_FILENO) == 0);
    char got[sizeof(first) + sizeof(final) + 1];
    ssize_t len = read(out[0], got, sizeof(got));
    if (pending) {
        assert(len == sizeof(first) + sizeof(final));
        assert(memcmp(got, first, sizeof(first)) == 0);
    } else {
        assert(len == sizeof(final));
    }
    assert(memcmp(got + (pending ? sizeof(first) : 0), final,
                  sizeof(final)) == 0);
    assert(result == -1);
    assert(close(src[0]) == 0 && close(out[0]) == 0);
    assert(close(in[0]) == 0 && close(in[1]) == 0);
}

/* Purpose: Run both final-drain cases.
 * Args: none.
 * Rets: 0 on success.
 */
int main(void)
{
    /* Run the buffered case first; restore stdout for the second fixture. */
    int out = dup(STDOUT_FILENO);
    assert(out >= 0);
    check_drain(1);
    assert(dup2(out, STDOUT_FILENO) == STDOUT_FILENO);
    assert(close(out) == 0);
    check_drain(0);
    return 0;
}
