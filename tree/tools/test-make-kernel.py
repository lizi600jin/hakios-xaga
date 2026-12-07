#!/usr/bin/env python3
"""Exercise kernel selection with fake builds; never build or access a device."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

WRAPPER = Path(__file__).with_name('make-kernel.sh')
KERNEL = Path('BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837')


class KernelSelectionTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='hakios-kernel-selection-')
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        (self.root / 'tools').mkdir()
        (self.root / 'xnu').mkdir()
        shutil.copyfile(WRAPPER, self.root / 'tools/make-kernel.sh')
        self.default = self.root / 'xnu-src/xnu-8796.121.2'
        self.isolated = self.root / 'logs/isolated source'
        for tree in (self.default, self.isolated):
            tree.mkdir(parents=True)
        self.write(self.default / KERNEL, 'stale default kernel')
        self.write(self.root / 'hakios-kernel', 'previous named kernel')
        self.script('xnu/sync-drivers.sh', 'printf "%s" "$1" > sync-called\n')
        self.write(self.root / 'tools/hakios-config.py',
                   'from pathlib import Path\nimport sys\nPath("config-called").write_text(sys.argv[-1])\n')
        self.script('xnu-build.sh', '''
printf '%s' "$XNU_SRC" > built-tree
mkdir -p "$XNU_SRC/BUILD/obj/DEVELOPMENT_ARM64_BCM2837"
printf '%s' 'new selected kernel' > "$XNU_SRC/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837"
if [ "${FAKE_FAILURE:-}" = symbols ]; then
    printf '%s\n' 'make[1]: *** [foo.symbolset] Error 2' 'make: *** [Makefile:1： all] 错误 2'
    exit 2
fi
if [ "${FAKE_FAILURE:-}" = compile ]; then
    printf '%s\n' 'make[1]: *** [headset.o] Error 1'
    exit 2
fi
''')

    def write(self, path, text):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)

    def script(self, path, text):
        target = self.root / path
        self.write(target, '#!/bin/bash\n' + text)
        target.chmod(0o755)

    def run_wrapper(self, *args, **variables):
        env = os.environ.copy()
        for key in ('XNU_SRC', 'KERNEL', 'KERNEL_LOG', 'FAKE_FAILURE'):
            env.pop(key, None)
        env.update(variables)
        return subprocess.run(['bash', str(self.root / 'tools/make-kernel.sh'), *args],
                              cwd=self.root, env=env, text=True, capture_output=True)

    def test_isolated_build_copies_selected_kernel_and_preserves_default(self):
        result = self.run_wrapper(XNU_SRC=str(self.isolated))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual((self.root / 'hakios-kernel').read_text(), 'new selected kernel')
        self.assertEqual((self.default / KERNEL).read_text(), 'stale default kernel')
        self.assertEqual((self.root / 'built-tree').read_text(), str(self.isolated))
        self.assertFalse((self.root / 'sync-called').exists())
        self.assertFalse((self.root / 'config-called').exists())

    def test_default_build_still_syncs_and_configures_its_tree(self):
        result = self.run_wrapper()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual((self.root / 'sync-called').read_text(), str(self.default))
        self.assertEqual((self.root / 'config-called').read_text(), str(self.default))
        self.assertEqual((self.root / 'hakios-kernel').read_text(), 'new selected kernel')

    def test_judge_cannot_accept_stale_default_when_selected_kernel_missing(self):
        log = self.root / 'judge.log'
        self.write(log, 'no compilation errors\n')
        result = self.run_wrapper('--judge', str(log), XNU_SRC=str(self.isolated))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('no kernel was produced', result.stdout)
        self.assertFalse((self.root / 'built-tree').exists())
        self.assertFalse((self.root / 'sync-called').exists())

    def test_judge_explicit_kernel_does_not_build_or_copy(self):
        log = self.root / 'judge.log'
        self.write(log, 'make[1]: *** [foo.symbolset] Error 2\n')
        self.write(self.isolated / KERNEL, 'explicit kernel')
        result = self.run_wrapper('--judge', str(log), KERNEL=str(self.isolated / KERNEL))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual((self.root / 'hakios-kernel').read_text(), 'previous named kernel')
        self.assertFalse((self.root / 'built-tree').exists())

    def test_known_symbolset_failure_uses_selected_artifact(self):
        result = self.run_wrapper(XNU_SRC=str(self.isolated), FAKE_FAILURE='symbols')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual((self.root / 'hakios-kernel').read_text(), 'new selected kernel')

    def test_compile_failure_preserves_previous_named_artifact(self):
        result = self.run_wrapper(XNU_SRC=str(self.isolated), FAKE_FAILURE='compile')
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual((self.root / 'hakios-kernel').read_text(), 'previous named kernel')

    def test_missing_explicit_copy_source_is_a_failure(self):
        result = self.run_wrapper(XNU_SRC=str(self.isolated), KERNEL=str(self.root / 'missing'))
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual((self.root / 'hakios-kernel').read_text(), 'previous named kernel')


if __name__ == '__main__':
    unittest.main()
