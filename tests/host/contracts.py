"""Run the same user contracts with one and two harts on fresh images."""
import argparse
from pathlib import Path
import re

from qemu_session import run_commands


def check(qemu, kernel, harts):
    names = ['contracts', 'fsseek', 'fschunk', 'contracts']
    commands = [('run ' + name + '.elf', str) for name in names]
    outputs = run_commands(qemu, kernel, commands, harts=harts, timeout=120)
    worker = turns = evictions = 0
    for name, output in zip(names, outputs):
        mark = '[chunk] 1 MiB' if name == 'fschunk' else f'[{name}] done'
        if mark not in output or '[run] result=37' not in output or 'FAIL' in output:
            raise RuntimeError(output)
        stats = dict((key, int(n)) for key, n in re.findall(r'(\w+)=(\d+)', output))
        if not stats['irq'] or not stats['wfi'] or not stats['returned']:
            raise RuntimeError(output)
        if name == 'contracts' and not (stats['dirty_outs'] and stats['groups']):
            raise RuntimeError(output)
        worker = stats['worker']
        turns = stats['io_turns']
        evictions = stats['evictions']
    if (harts == 2) != bool(worker) or not evictions or (harts == 1 and not turns):
        raise RuntimeError(str(outputs))
    print(f'PASS harts={harts} worker={worker} io_turns={turns} evictions={evictions}')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--kernel', type=Path, required=True)
    parser.add_argument('--qemu', required=True)
    args = parser.parse_args()
    for count in (1, 2):
        check(args.qemu, args.kernel.resolve(), count)
