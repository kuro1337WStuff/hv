"""No tracked file holds the label of a planted defect.

Tests are checked by putting a deliberate defect into a copy of the source and requiring that a test
fails. Such a defect carries a label, so that a plain search finds it and it cannot stay unnoticed.
"""
from pathlib import Path
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[2]
# Written in two pieces, so that this file does not match.
LABEL = 'HV-' + r'PLANT\([A-Za-z0-9_-]+\)'


class PlantMarkerTest(unittest.TestCase):
    def test_no_tracked_file_holds_a_label(self):
        found = subprocess.run(['git', '-C', str(ROOT), 'grep', '--no-color', '-n', '-a', '-E', LABEL],
                               capture_output=True, text=True, errors='replace')
        # git grep exits 1 when nothing matches, 0 on a match and higher when it could not search.
        self.assertEqual(found.returncode, 1, 'planted defect or failed search:\n' + found.stdout + found.stderr)


if __name__ == '__main__':
    unittest.main()
