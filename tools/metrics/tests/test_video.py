import sys
import threading
import unittest

from tw_metrics import video
from tw_metrics.errors import MetricsError

NOISY = ("import sys\n"
         "sys.stderr.write('x' * 2000000)\n"
         "sys.stderr.flush()\n"
         "sys.stdout.buffer.write(bytes(2 * 2 * 3 * 2))\n"
         "sys.stdout.flush()\n")


class Streaming(unittest.TestCase):
    def run_stream(self, script):
        result = {}

        def work():
            try:
                result["n"] = len(list(video._stream([sys.executable, "-c", script], 2, 2, "x")))
            except MetricsError as e:
                result["error"] = str(e)

        t = threading.Thread(target=work, daemon=True)
        t.start()
        t.join(30)
        self.assertFalse(t.is_alive(), "deadlock: stderr is not drained")
        return result

    def test_chatty_stderr_does_not_deadlock(self):
        # Warnings on stderr are an error at the end, but must never block the pipe first.
        r = self.run_stream(NOISY)
        self.assertIn("error", r)

    def test_clean_stream(self):
        r = self.run_stream("import sys\nsys.stdout.buffer.write(bytes(24))\n")
        self.assertEqual(r["n"], 2)


if __name__ == "__main__":
    unittest.main()
