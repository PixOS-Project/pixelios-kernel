#!/usr/bin/env python3
"""Host test for pr_rules.py: builds throwaway git repos and checks each rule passes and fails as documented.
usage: python3 -I .github/scripts/test_pr_rules.py"""
import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(HERE, 'pr_rules.py')


class Repo:
    def __init__(self, tmp):
        self.d = tmp
        self.git('init', '-q', '-b', 'main')
        self.write('README.md', 'x\n')
        self.write('shim/ufs.c', 'int a;\n')
        self.write('tools/test-bluejay-boot.py', 'pass\n')
        self.write('xnu/patches/0001-a.patch', 'p\n')
        self.write('device/google/bluejay/board.json', '{}\n')
        self.base = self.commit('base')

    def git(self, *a):
        return subprocess.run(['git', '-C', self.d, '-c', 'user.name=t', '-c', 'user.email=t@t', *a],
                              check=True, capture_output=True, text=True).stdout.strip()

    def write(self, path, text, mode='w'):
        p = os.path.join(self.d, path)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, mode) as f:
            f.write(text)

    def commit(self, msg):
        self.git('add', '-A')
        self.git('commit', '-q', '-m', msg)
        return self.git('rev-parse', 'HEAD')

    def rules(self, profile='kernel', labels=''):
        r = subprocess.run([sys.executable, '-I', SCRIPT, '--profile', profile, '--labels', labels,
                            self.base, 'HEAD'], cwd=self.d, capture_output=True, text=True)
        return r.returncode, r.stdout


class PrRules(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.r = Repo(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def test_small_change_passes(self):
        self.r.write('shim/ufs.c', 'int b;\n', 'a')
        self.r.write('xnu/patches/0002-b.patch', 'q\n')
        self.r.commit('small')
        rc, out = self.r.rules()
        self.assertEqual(rc, 0, out)
        self.assertIn('RESULT: PASS', out)

    def test_binary_fails_even_with_label(self):
        self.r.write('tools/probe', '\x00\x01bin', 'w')
        self.r.commit('bin')
        rc, out = self.r.rules(labels='maintainer-approved')
        self.assertEqual(rc, 1)
        self.assertIn('prebuilt binaries', out)

    def test_size_limit_and_docs_exempt(self):
        self.r.write('docs/long.md', 'l\n' * 5000)
        self.r.commit('docs')
        self.assertEqual(self.r.rules()[0], 0)
        self.r.write('tools/big.py', 'x = 1\n' * 1501)
        self.r.commit('code')
        rc, out = self.r.rules()
        self.assertEqual(rc, 1)
        self.assertIn('PR too large', out)
        self.assertEqual(self.r.rules(labels='maintainer-approved')[0], 0)

    def test_protected_audit_change_fails(self):
        self.r.write('tools/test-bluejay-boot.py', 'pass  # looser\n')
        self.r.commit('audit')
        rc, out = self.r.rules()
        self.assertEqual(rc, 1)
        self.assertIn('tools/test-bluejay-boot.py', out)

    def test_new_audit_module_is_fine(self):
        self.r.write('tools/audit_newboard.py', 'pass\n')
        self.r.commit('new audit')
        self.assertEqual(self.r.rules()[0], 0)

    def test_existing_patch_edit_fails(self):
        self.r.write('xnu/patches/0001-a.patch', 'changed\n')
        self.r.commit('edit patch')
        rc, out = self.r.rules()
        self.assertEqual(rc, 1)
        self.assertIn('existing kernel patch changed', out)

    def test_new_board_with_shared_change_fails(self):
        self.r.write('device/google/newboard/board.json', '{}\n')
        self.r.write('shim/ufs.c', 'int c;\n', 'a')
        self.r.commit('board + shared')
        rc, out = self.r.rules()
        self.assertEqual(rc, 1)
        self.assertIn('new: device/google/newboard', out)

    def test_existing_board_with_shared_change_is_one_concern(self):
        self.r.write('device/google/bluejay/notes.md', 'n\n')
        self.r.write('shim/ufs.c', 'int c;\n', 'a')
        self.r.commit('existing board')
        self.assertEqual(self.r.rules()[0], 0)

    def test_userland_profile_skips_kernel_rules(self):
        self.r.write('xnu/patches/0001-a.patch', 'changed\n')
        self.r.commit('edit patch')
        self.assertEqual(self.r.rules('userland')[0], 0)


if __name__ == '__main__':
    unittest.main()
