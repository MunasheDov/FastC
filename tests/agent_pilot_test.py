import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))
import agent_pilot as pilot


def reference(n):
    base = pilot.fixture(n, 'c.in')
    ref = pilot.fixture(n, 'ref')
    if n == '2':
        return base.replace('            st->toggles = value << i;\n', ref)
    anchor = {'1': '    ui_pop_size(app);', '3': '    if (t->is_light)',
              '4': '    if (set_date_mode >= 0) undo_push'}[n]
    return base.replace(anchor, ref + anchor, 1)


class PilotTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        pilot.prepare(self.root)

    def test_trials(self):
        server = subprocess.Popen([sys.executable, pilot.HERE, 'serve', self.root], stdout=subprocess.PIPE)
        try:
            self.assertEqual(server.stdout.readline(), b'READY\n')
            for n in '1234':
                with self.subTest(n=n):
                    self.assertEqual(len({(self.root / (n+a) / 'TASK').read_bytes() for a in 'ABC'}), 1)
                    for source, ok in [(pilot.fixture(n, 'c.in'), False), (reference(n), True)]:
                        for arm in 'AB':
                            folder = self.root / (n + arm)
                            (folder / pilot.editable(n)).write_text(source)
                            result = subprocess.run([sys.executable, pilot.HERE, 'check'], cwd=folder,
                                                    timeout=20, capture_output=True, text=True)
                            self.assertEqual(result.returncode, int(not ok), result)
                            if arm == 'A':
                                cold = result.stdout
                                grade = subprocess.run([sys.executable, pilot.HERE, 'grade', self.root, n+'A'],
                                                       timeout=30, capture_output=True, text=True)
                                self.assertEqual(grade.returncode, int(not ok), grade)
                                self.assertEqual(json.loads(grade.stdout)['edge'] == 'PASS', ok)
                                edge = json.loads((self.root / 'checks.jsonl').read_text().splitlines()[-1])
                                if not ok:
                                    self.assertIn(edge['failure'], ('widget', 'assertion'))
                            else:
                                self.assertEqual(result.stdout, cold)
                            if not ok:
                                self.assertIn('expected' if n != '1' else 'click-widget step', result.stdout)
                    self.assertEqual(pilot.request(self.root, n+'B'), 'PASS')
                    row = json.loads((self.root / 'checks.jsonl').read_text().splitlines()[-1])
                    self.assertTrue(row['reused'])
                    self.assertEqual(row['reload']['gen'], '4')
        finally:
            if server.poll() is None:
                pilot.request(self.root, 'stop')
            server.wait(timeout=15)
            server.stdout.close()
        self.assertEqual(server.returncode, 0)

    def test_restrict(self):
        folder = self.root / '1C'
        (folder / 'app.c').write_text(reference('1'))
        (folder / 'app_state.h').write_text('')
        self.assertIn('protected', pilot.run(self.root, '1C'))
        (folder / 'other').touch()
        self.assertIn('unexpected', pilot.run(self.root, '1C'))


if __name__ == '__main__':
    unittest.main()
