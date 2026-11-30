#!/usr/bin/env python3
"""Prepare the real game's Linux modules using a local installation config."""
import argparse
import json
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from elfprep import Elf  # noqa: E402
import games  # noqa: E402
import localconfig  # noqa: E402


def plan(config, tool=None):
    game = games.profile(config)
    root = Path(config['linux_root'])
    paths = [p for d in game['lib_dirs'] for p in sorted((root / d).glob('*.so'))]
    # Excluded modules (tools, DXVK...): see tools/games.py.
    excluded = set(game['excluded'])
    if tool:
        if game['name'] != 'portal2':
            raise ValueError('Puzzle Maker compilers require --game portal2')
        excluded |= {'client.so', 'server.so', 'launcher.so', 'matchmaking.so', 'puzzlemaker_dll.so'}
        excluded -= {'bsppack.so', 'vrad_dll.so', 'vvis_dll.so'}
    paths = [p for p in paths if p.name not in excluded]
    order = ['libtier0.so', 'libvstdlib.so', 'libsteam_api.so', 'libtogl.so']
    by_name = {p.name: p for p in paths}
    paths = [by_name.pop(name) for name in order if name in by_name] + sorted(by_name.values())
    result = []
    # vbsp_linux is ET_EXEC and occupies 0x08048000..0x1075e324. Shared
    # libraries must start above it; the game retains its original addresses.
    base = 0x11000000 if tool else 0x10000000
    for p in paths:
        module = Elf(p, base, len(result) + 1)
        extent = max(load[2] + load[5] for load in module.loads)
        result.append((p, base, extent))
        step = 0x1000000 if len(result) <= 2 else 0x100000
        base = (base + extent + step - 1) & ~(step - 1)
    p = root / 'bin/linux32' / f'{tool}_linux' if tool else root / game['program']
    if tool and not p.is_file():
        raise ValueError(f'map compiler missing: {p}')
    if p.is_file():
        program_base = 0 if tool else base
        module = Elf(p, program_base, len(result) + 1)
        extent = max(load[2] + load[5] for load in module.loads)
        result.append((p, program_base, extent))
        base = max(base, program_base + extent)
    # Match the corresponding RT_VM_BEGIN in runtime/rt.h.
    if base > (0x30000000 if tool else 0x21000000):
        raise ValueError('module plan overlaps reserved guest mmap space')
    return result


def plan_pe(config):
    """Windows modules of a `format: pe` profile, from game_root (the Windows
    copy): whitelist order, consecutive 64 KB-aligned bases (tools/winprep.py)."""
    import winprep
    game = games.profile(config)
    root = Path(config['game_root'])
    found = {}
    for directory in game['lib_dirs']:
        for path in sorted((root / directory).iterdir()) if (root / directory).is_dir() else []:
            found.setdefault(path.name.lower(), path)
    missing = [name for name in game['modules'] if name.lower() not in found]
    if missing:
        raise SystemExit(f'missing Windows modules under {root}: {", ".join(missing)}')
    return winprep.plan([found[name.lower()] for name in game['modules']])


def copy_bin_data(config, out):
    """bin/ files of a `format: pe` profile that are not modules (dxsupport.cfg...)
    into <prep>/bin, where runtime/win_file.c finds them without the game's bin/."""
    import shutil
    game = games.profile(config)
    root = Path(config['game_root'])
    (out / 'bin').mkdir(exist_ok=True)
    names = {p.name.lower(): p for p in (root / 'bin').iterdir()} if (root / 'bin').is_dir() else {}
    for name in game.get('bin_data', ()):
        source = names.get(name.lower())
        if source:
            shutil.copy2(source, out / 'bin' / source.name)
        else:
            print(f'gameprep: bin/{name} missing under {root} (optional)')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    games.add_argument(parser)
    parser.add_argument('--tool', choices=('vbsp',), help='prepare the Portal 2 map compiler host')
    parser.add_argument('--config', type=Path, default=localconfig.DEFAULT_PATH)
    parser.add_argument('--out', type=Path, help='default: <build_dir>/prep of the game (tools/games.py)')
    args = parser.parse_args()
    config = localconfig.game_config(localconfig.load(args.config), args.game)
    if games.profile(config).get('format') == 'pe':
        out = args.out or games.ROOT / games.profile(config)['build_dir'] / 'prep'
        out.mkdir(parents=True, exist_ok=True)
        modules = plan_pe(config)
        command = [sys.executable, str(Path(__file__).with_name('winprep.py')), '--out', str(out),
                   '--program', games.profile(config)['program']]
        command.extend(f'{p}@{base:#x}' for p, base in modules)
        subprocess.run(command, check=True)
        copy_bin_data(config, out)
        return
    if not config.get('linux_root'):
        parser.exit(1, f'no linux_root for {config["game"]} in {args.config}: run ./setup.sh --game {config["game"]}\n')
    default_build = 'build/tools/vbsp' if args.tool else games.profile(config)['build_dir']
    args.out = args.out or games.ROOT / default_build / 'prep'
    modules = plan(config, args.tool)
    args.out.mkdir(parents=True, exist_ok=True)
    (args.out / 'plan.json').write_text(json.dumps([{'path': str(p), 'base': hex(base), 'size': size}
                                                 for p, base, size in modules], indent=2) + '\n')
    command = [sys.executable, str(Path(__file__).with_name('elfprep.py')), '--out', str(args.out),
               '--program', f'{args.tool}_linux' if args.tool else games.profile(config)['program']]
    command.extend(f'{p}@{base:#x}' for p, base, _ in modules)
    subprocess.run(command, check=True)


if __name__ == '__main__':
    main()
