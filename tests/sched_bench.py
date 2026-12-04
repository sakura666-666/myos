"""兼容旧命令；测试实现位于 user/tests/host/sched_bench.py。"""
from pathlib import Path
from runpy import run_path


if __name__ == '__main__':
    run_path(str(Path(__file__).resolve().parents[1] / 'user' / 'tests' / 'host' / 'sched_bench.py'),
             run_name='__main__')
