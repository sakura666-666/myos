"""兼容旧命令；测试实现位于 user/tests/host/sched_bench.py。"""
from pathlib import Path
from runpy import run_path
import sys


if __name__ == '__main__':
    script = Path(__file__).resolve().parents[1] / 'user' / 'tests' / 'host' / 'sched_bench.py'
    sys.path.insert(0, str(script.parent))
    run_path(str(script), run_name='__main__')
