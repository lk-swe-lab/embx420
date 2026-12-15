"""Relay standard MCP stdio to the private socket in the current directory."""
import os
import socket
import stat
import struct
import sys
import threading


def credential(directory):
    """Read a 32-byte token from a private regular file."""
    flags = os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK
    with os.fdopen(os.open('relay.token', flags,
                           dir_fd=directory), 'rb') as file:
        info = os.fstat(file.fileno())
        if (not stat.S_ISREG(info.st_mode) or info.st_uid != os.geteuid()
                or stat.S_IMODE(info.st_mode) != 0o600):
            raise ValueError('invalid credential file')
        key = file.read(33)
    if len(key) != 32:
        raise ValueError('invalid credential length')
    return key


def admit(peer):
    """Check the local endpoint and complete token admission."""
    directory = os.open('.', os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        info = os.fstat(directory)
        if info.st_uid != os.geteuid() or stat.S_IMODE(info.st_mode) != 0o700:
            raise ValueError('invalid run directory')
        info = os.stat('mcp.sock', dir_fd=directory, follow_symlinks=False)
        if (not stat.S_ISSOCK(info.st_mode) or info.st_uid != os.geteuid()
                or stat.S_IMODE(info.st_mode) != 0o600):
            raise ValueError('invalid socket')
        key = credential(directory)
        peer.settimeout(3)
        peer.connect(f'/proc/self/fd/{directory}/mcp.sock')
        layout = struct.Struct('iII')
        _, uid, _ = layout.unpack(peer.getsockopt(socket.SOL_SOCKET,
                                                  socket.SO_PEERCRED,
                                                  layout.size))
        if uid != os.geteuid():
            raise ValueError('invalid server owner')
        peer.sendall(key)
        if peer.recv(1) != b'\x01':
            raise ValueError('admission refused')
        peer.settimeout(None)
    finally:
        os.close(directory)


def forward_input(peer):
    """Send standard input to the peer, then close the send direction."""
    try:
        while chunk := os.read(0, 4096):
            peer.sendall(chunk)
    except OSError:
        pass
    try:
        peer.shutdown(socket.SHUT_WR)
    except OSError:
        pass


def main():
    """Relay bytes after admission and report connection failures."""
    try:
        if len(sys.argv) != 1:
            raise ValueError('relay takes no arguments')
        with socket.socket(socket.AF_UNIX) as peer:
            admit(peer)
            threading.Thread(target=forward_input, args=(peer,),
                             daemon=True).start()
            while chunk := peer.recv(4096):
                pending = memoryview(chunk)
                while pending:
                    pending = pending[os.write(1, pending):]
    except (OSError, ValueError):
        print('aishell MCP relay closed', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
