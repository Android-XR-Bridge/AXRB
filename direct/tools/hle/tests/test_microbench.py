"""Tests of microbench.py's table; nothing is built or run.

usage: python -m unittest discover -s direct/tools/hle/tests -v
"""
import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent))
import microbench  # noqa: E402

OUTPUT = """    0.002 1 I/memory: guest arena 1000000000-7f00000000 (444 GiB)
bench memcpy 7                          5.93
bench mutex lock+unlock                19.88
bench fib(16)                        5771.20
hle bench: done
"""


class Microbench(unittest.TestCase):
    def test_parse(self):
        self.assertEqual(microbench.parse(OUTPUT), {"memcpy 7": 5.93, "mutex lock+unlock": 19.88, "fib(16)": 5771.2})

    def test_best_of_rounds(self):
        self.assertEqual(microbench.best([{"a": 3.0, "b": 1.0}, {"a": 2.0, "b": 4.0}]), {"a": 2.0, "b": 1.0})

    def test_table_leaves_out_small_differences(self):
        text = microbench.table({"a": 10.0, "b": 10.0, "gone": 1.0}, {"a": 5.0, "b": 9.9}, 4)
        self.assertEqual(text.split(), ["a", "10.00", "5.00", "-50.0%"])


if __name__ == "__main__":
    unittest.main()
