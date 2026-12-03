/* Summary: Force interrupted and short I/O on a real local connection.
 * Purpose: Check that socket-ping resumes at the correct byte.
 */
#include "cmd_socket_ping.h" /* cmd_socket_ping_spec. */
#include <errno.h> /* errno, EINTR. */
#include <sys/socket.h> /* size_t, ssize_t. */

ssize_t __real_send(int fd, const void *buf, size_t len, int flags);
ssize_t __real_recv(int fd, void *buf, size_t len, int flags);

static unsigned sends;
static unsigned reads;

/* Purpose: Interrupt the first send and limit later sends to two bytes.
 * Args: fd, buf, len, and flags are the send arguments.
 * Rets: The injected failure or the real send result.
 */
ssize_t __wrap_send(int fd, const void *buf, size_t len, int flags)
{
    if (++sends == 1) {
        errno = EINTR;
        return -1;
    }
    return __real_send(fd, buf, len > 2 ? 2 : len, flags);
}

/* Purpose: Interrupt the first receive and limit later reads to two bytes.
 * Args: fd, buf, len, and flags are the recv arguments.
 * Rets: The injected failure or the real recv result.
 */
ssize_t __wrap_recv(int fd, void *buf, size_t len, int flags)
{
    if (++reads == 1) {
        errno = EINTR;
        return -1;
    }
    return __real_recv(fd, buf, len > 2 ? 2 : len, flags);
}

/* Purpose: Run the real callback and check that the I/O faults were used.
 * Args: argc and argv are the command invocation arguments.
 * Rets: Command status, or 98 if no short I/O was observed.
 */
int main(int argc, char **argv)
{
    int status = cmd_socket_ping_spec.run(argc, argv);
    return status == 0 && (sends != 4 || reads < 3) ? 98 : status;
}
