"""Summary: Verify owned installation and exact removal through real MCP.

Purpose: Keep the original two remote acceptance gates executable.
Restart is required only to reuse a retired identity, not to remove its files.
"""
import os
import unittest

from test_remote_admin_local import RemoteAdminLocal, VERSION, inventory


class RemoteUninstallContract(RemoteAdminLocal):
    def test_remote_install_creates_real_core_ownership(self):
        with self.host() as (peer, _):
            installed = self.install(peer)
            self.assertIn('user.aishell.owned-v3', os.listxattr(installed),
                          'remote install has no core ownership evidence')
            self.assertEqual(len(os.getxattr(installed,
                             'user.aishell.owned-v3')), 32)

    def test_inactive_owned_release_is_actually_uninstalled(self):
        with self.host() as (peer, _):
            installed = self.install(peer)
            sibling = installed.parent / 'operator-data'
            sibling.mkdir(mode=0o700)
            keep = sibling / 'keep'
            keep.write_bytes(b'not owned by the package service\n')
            before = inventory(sibling)
            self.assertIn('pkg_uninstall', peer.names(),
                          'admin MCP has no exact uninstall tool')
            result = self.status(peer.call('pkg_uninstall', {
                'name': 'hello', 'version': VERSION}))
            self.assertEqual(result, {'status': 'ok', 'committed': True,
                                      'cleanup_pending': False,
                                      'restart_required': True})
            self.assertFalse(installed.exists(), 'success must remove bytes')
            self.assertFalse(list(installed.parent.glob('.removed-*')))
            self.assertEqual(inventory(sibling), before)
            self.assertNotIn('hello', peer.names())
            self.assertIn(
                'error', peer.call('hello', {'name': 'must not run'}))
        with self.host() as (peer, _):
            self.assertFalse(installed.exists())
            self.assertNotIn('hello', peer.names())
            self.assertEqual(inventory(sibling), before)


def load_tests(loader, tests, pattern):
    """Keep these two held gates separate from inherited baseline checks."""
    return unittest.TestSuite(RemoteUninstallContract(name) for name in (
        'test_remote_install_creates_real_core_ownership',
        'test_inactive_owned_release_is_actually_uninstalled'))


if __name__ == '__main__':
    unittest.main(verbosity=2)
