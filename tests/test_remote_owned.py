"""Summary: Check exact owned administration through the real MCP host.
Purpose: Keep refusal, commit truth, routing and source preservation distinct.
"""
import json
import os
import socket
import time
import unittest
from test_remote_admin_local import (RemoteAdminLocal, VERSION, CATALOG,
                                     Peer, inventory)


class RemoteOwned(RemoteAdminLocal):
    def setUp(self):
        super().setUp()
        self.catalog_before = inventory(CATALOG.parent)

    def tearDown(self):
        self.assertEqual(inventory(CATALOG.parent), self.catalog_before)
        super().tearDown()

    def remove(self, peer, status='ok', committed=True, pending=False):
        reply = peer.call(
            'pkg_uninstall', {'name': 'hello', 'version': VERSION})
        self.assertEqual(reply['result']['isError'], status != 'ok', reply)
        value = self.status(reply)
        self.assertEqual(value, {'status': status, 'committed': committed,
                                 'cleanup_pending': pending,
                                 'restart_required': committed})
        wire = json.dumps(reply)
        for private in (str(self.home), '.removed-', 'diagnostic', 'residue'):
            self.assertNotIn(private, wire)
        return value

    def test_full_owned_cycle_remove_reconnect_and_restart(self):
        capture = self.base / 'proposal-catalog'
        helper = self.base / 'local-helper'
        helper.write_text(
            '#!/usr/bin/python3\n'
            'import sys\nfrom pathlib import Path\n'
            f'Path({str(capture)!r}).write_bytes(sys.stdin.buffer.read())\n'
            'print(\'{"name":"hello","arguments":{"name":"local"}}\')\n')
        helper.chmod(0o700)
        self.env['BNF_NL_HELPER'] = str(helper)
        with self.host() as (peer, run):
            installed = self.install(peer)
            self.assertEqual(
                {n: h for n, (h, _) in inventory(installed).items()},
                {n: h for n, (h,
                              _) in self.source_before.items()})
            args = {'name': 'hello', 'version': VERSION}
            self.assertNotIn('hello', peer.names())
            self.assertEqual(
                self.status(peer.call('pkg_activate', args))['status'], 'ok')
            self.assertIn(
                'offline cycle', json.dumps(peer.call('hello',
                                                      {'name':
                                                       'offline cycle'})))
            peer.host.stdin.write(b'@ local catalog check\nno\n')
            peer.host.stdin.flush()
            deadline = time.monotonic() + 5
            while not capture.exists() and time.monotonic() < deadline:
                time.sleep(0.005)
            self.assertTrue(capture.exists(), 'local helper was not called')
            local_catalog = json.loads(capture.read_bytes())
            local_names = {tool['name'] for tool in local_catalog['tools']}
            self.assertIn('hello', local_names)
            self.assertTrue(local_names.isdisjoint({
                'pkg_activate', 'pkg_deactivate', 'pkg_uninstall',
                'pkg_install', 'pkg_upload_begin', 'pkg_upload_chunk',
                'pkg_upload_finish', 'pkg_upload_abort'}))
            before = inventory(installed)
            self.remove(peer, 'active', False)
            self.assertEqual(inventory(installed), before)
            self.assertIn('hello', peer.names())
            self.assertEqual(
                self.status(peer.call('pkg_deactivate', args))['status'], 'ok')
            self.remove(peer)
            self.assertFalse(installed.exists())
            self.assertFalse(list(installed.parent.glob('.removed-*')))
            self.assertNotIn('hello', peer.names())
            self.assertIn('error', peer.call('hello', {'name': 'gone'}))
            self.remove(peer, 'not_found', False)
            peer.close()
            again = Peer(peer.host, run)
            try:
                self.assertNotIn('hello', again.names())
                self.remove(again, 'not_found', False)
                upload = self.upload(again)
                self.assertEqual(
                    self.status(again.call('pkg_upload_finish',
                                           {'upload_id': upload}))['status'],
                    'ok')
                refused = self.status(
                    again.call('pkg_install', {'upload_id': upload}))
                self.assertEqual(
                    refused, {'status': 'restart_required',
                              'committed': False})
                self.assertFalse(installed.exists())
            finally:
                again.close()
        with self.host() as (peer, _):
            self.assertNotIn('hello', peer.names())
            self.remove(peer, 'not_found', False)
            self.assertTrue(self.install(peer).exists())

    def test_exact_shape_tokens_and_wrong_identity_preserve_files(self):
        with self.host() as (peer, _):
            installed = self.install(peer)
            before = inventory(installed)
            for args in ({}, {'name': 'hello'}, {'name': 1,
                                                 'version': VERSION},
                         {'name': 'hello', 'version': VERSION, 'force': True}):
                self.assertIn('error', peer.call('pkg_uninstall', args), args)
            for name, version in (('../hello', VERSION), ('hello', '../x'),
                                  ('*', VERSION), ('hello', ''), ('hello\n',
                                                                  VERSION)):
                reply = self.status(
                    peer.call('pkg_uninstall', {'name': name,
                                                'version': version}))
                self.assertEqual(reply['status'], 'invalid_request', reply)
                self.assertFalse(reply['committed'])
            for name, version in (('other', VERSION), ('hello', '9.9.9')):
                reply = self.status(
                    peer.call('pkg_uninstall', {'name': name,
                                                'version': version}))
                self.assertEqual(reply['status'], 'not_found', reply)
                self.assertFalse(reply['committed'])
            self.assertEqual(inventory(installed), before)
            self.assertFalse(list(installed.parent.glob('.removed-*')))

    def test_unowned_copy_is_refused_without_mutation(self):
        with self.host() as (peer, _):
            installed = self.install(peer)
            os.removexattr(installed, 'user.aishell.owned-v3')
            before = inventory(installed)
            self.remove(peer, 'rejected', False)
            self.assertEqual(inventory(installed), before)
            self.assertFalse(list(installed.parent.glob('.removed-*')))

    def test_changed_file_is_refused_without_mutation(self):
        with self.host() as (peer, _):
            installed = self.install(peer)
            payload = installed / 'docs/hello.md'
            old = payload.stat()
            data = payload.read_bytes()
            payload.write_bytes(bytes([data[0] ^ 1]) + data[1:])
            os.utime(payload, ns=(old.st_atime_ns, old.st_mtime_ns))
            before = inventory(installed)
            self.remove(peer, 'rejected', False)
            self.assertEqual(inventory(installed), before)
            self.assertFalse(list(installed.parent.glob('.removed-*')))

    def test_uninstall_without_upload_digest_and_one_peer_auth(self):
        with self.host() as (peer, _):
            installed = self.install(peer)
        with self.host(digest=False) as (peer, run):
            self.assertIn('pkg_uninstall', peer.names())
            self.assertNotIn('pkg_install', peer.names())
            second = socket.socket(socket.AF_UNIX)
            second.settimeout(2)
            fd = os.open(run, os.O_RDONLY | os.O_DIRECTORY)
            try:
                second.connect(f'/proc/self/fd/{fd}/mcp.sock')
                try:
                    second.sendall((run / 'server.token').read_bytes())
                    self.assertNotEqual(second.recv(1), b'\x01')
                except (ConnectionResetError, BrokenPipeError):
                    pass
            finally:
                second.close()
                os.close(fd)
            self.remove(peer)
            self.assertFalse(installed.exists())


def load_tests(loader, tests, pattern):
    return unittest.TestSuite(RemoteOwned(name) for name in
                              sorted(RemoteOwned.__dict__)
                              if name.startswith('test_'))


if __name__ == '__main__':
    unittest.main(verbosity=2)
