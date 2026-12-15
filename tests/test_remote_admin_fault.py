"""Summary: Check real admin transaction faults through the MCP socket.
Purpose: Distinguish refusal, committed residue, late close and lost replies.
"""
import os
import unittest
from test_remote_owned import RemoteOwned
from test_remote_admin_local import Peer, VERSION, inventory


class RemoteAdminFault(RemoteOwned):
    def test_detach_fault_preserves_owned_files(self):
        self.env['AISHELL_ADMIN_FAULT'] = 'detach'
        with self.host() as (peer, _):
            installed = self.install(peer)
            before = inventory(installed)
            self.remove(peer, 'io_error', False)
            self.assertEqual(inventory(installed), before)
            self.assertFalse(list(installed.parent.glob('.removed-*')))
            self.remove(peer)
            self.assertFalse(installed.exists())

    def test_cleanup_fault_reports_private_residue_without_readoption(self):
        self.env['AISHELL_ADMIN_FAULT'] = 'cleanup'
        with self.host() as (peer, _):
            installed = self.install(peer)
            self.remove(peer, 'committed_with_error', True, True)
            self.assertFalse(installed.exists())
            residue = list(installed.parent.glob('.removed-*'))
            self.assertEqual(len(residue), 1)
            before = inventory(residue[0])
            self.remove(peer, 'not_found', False)
            self.assertEqual(inventory(residue[0]), before)
            self.assertNotIn('hello', peer.names())
            rows = peer.call('pkg_list', {})
            self.assertNotIn('hello', str(self.status(rows)))
        with self.host() as (peer, _):
            self.remove(peer, 'not_found', False)
            self.assertEqual(inventory(residue[0]), before)

    def test_late_close_fault_reports_removed_without_residue(self):
        self.env['AISHELL_ADMIN_FAULT'] = 'close'
        with self.host() as (peer, _):
            installed = self.install(peer)
            self.remove(peer, 'committed_with_error', True, False)
            self.assertFalse(installed.exists())
            self.assertFalse(list(installed.parent.glob('.removed-*')))
            self.remove(peer, 'not_found', False)

    def test_install_close_fault_preserves_publication_and_inactivity(self):
        self.env['AISHELL_ADMIN_FAULT'] = 'install-close'
        with self.host() as (peer, _):
            upload = self.upload(peer)
            self.assertEqual(
                self.status(peer.call('pkg_upload_finish',
                                      {'upload_id': upload}))['status'], 'ok')
            reply = self.status(
                peer.call('pkg_install', {'upload_id': upload}))
            self.assertEqual(reply, {'status': 'committed_with_error',
                                     'committed': True, 'name': 'hello',
                                     'version': VERSION})
            installed = self.home / '.mysh/pkgs' / ('hello-' + VERSION)
            self.assertTrue(installed.exists())
            self.assertEqual(
                len(os.getxattr(installed, 'user.aishell.owned-v3')), 32)
            self.assertNotIn('hello', peer.names())
            self.remove(peer)

    def test_lost_output_does_not_undo_completed_removal(self):
        self.env['AISHELL_ADMIN_FAULT'] = 'output'
        with self.host() as (peer, run):
            installed = self.install(peer)
            with self.assertRaises(AssertionError):
                peer.call('pkg_uninstall', {'name': 'hello',
                                            'version': VERSION})
            self.assertFalse(installed.exists())
            self.assertFalse(list(installed.parent.glob('.removed-*')))
            peer.close()
            again = Peer(peer.host, run)
            try:
                self.remove(again, 'not_found', False)
                self.assertNotIn('hello', again.names())
            finally:
                again.close()


def load_tests(loader, tests, pattern):
    return unittest.TestSuite(RemoteAdminFault(name) for name in
                              sorted(RemoteAdminFault.__dict__)
                              if name.startswith('test_'))


if __name__ == '__main__':
    unittest.main(verbosity=2)
