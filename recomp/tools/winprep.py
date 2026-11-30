#!/usr/bin/env python3
"""Lay out the Windows (PE32) modules of a Source game at fixed guest addresses
and resolve their imports offline, for the same lifting pipeline as the Linux
ELF modules (tools/elfprep.py, tools/lift.py).

Every DLL is rebased (its .reloc table applied) to a base chosen here, its
import address tables (IAT) are filled: a function of another prepared DLL gets
that export's address, a function of a system or host DLL (kernel32, user32,
SDL2, FreeType, steam_api...) gets a thunk address that the runtime routes to a
shim by name (runtime/win_*.c, or the Linux shims for SDL2/FreeType/Steam,
whose ABI is the same).

Each module is written as a small ELF32 container whose sections and PT_LOAD
segments hold the mapped PE image at its RVAs, so objdump, the jump-table
recognition and rt_load_images treat it like an ELF module. The PE headers stay
mapped at the base (HMODULE == base), as Windows code reads them.

    python3 tools/winprep.py --out build/portal1win/prep bin/tier0.dll@0x10000000 ...

Thunk names: `<dll>!<function>` for system DLLs (kernel32!CreateFileA,
ws2_32!select: no clash with the libc shims of the same name), the bare name for
the host-bridged DLLs (SDL_Init, FT_Init_FreeType, SteamAPI_Init,
Direct3DCreate9Ex).
"""
import argparse
import json
import os
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from peprep import PeImage  # noqa: E402

THUNK_BASE = 0xF0000000
THUNK_STRIDE = 0x10
FILE_OFFSET = 0x10000          # mapped image bytes start here in the ELF container
PAGE = 0x1000

# DLLs not translated whose functions keep their own names: the runtime already
# implements them for the Linux build (same cdecl/stdcall ABI on i386).
HOST_BRIDGED = {'sdl2.dll', 'libfreetype-6.dll', 'libfontconfig-1.dll', 'steam_api.dll', 'dxvk_d3d9.dll'}

# Winsock imports by ordinal (wsock32 and ws2_32 number some functions differently).
WSOCK32_ORDINALS = {1: 'accept', 2: 'bind', 3: 'closesocket', 4: 'connect', 5: 'getpeername', 6: 'getsockname',
                    7: 'getsockopt', 8: 'htonl', 9: 'htons', 10: 'inet_addr', 11: 'inet_ntoa', 12: 'ioctlsocket',
                    13: 'listen', 14: 'ntohl', 15: 'ntohs', 16: 'recv', 17: 'recvfrom', 18: 'select', 19: 'send',
                    20: 'sendto', 21: 'setsockopt', 22: 'shutdown', 23: 'socket', 51: 'gethostbyaddr',
                    52: 'gethostbyname', 53: 'getprotobyname', 54: 'getprotobynumber', 55: 'getservbyname',
                    56: 'getservbyport', 57: 'gethostname', 101: 'WSAAsyncSelect', 111: 'WSAGetLastError',
                    112: 'WSASetLastError', 115: 'WSAStartup', 116: 'WSACleanup', 151: '__WSAFDIsSet'}
WS2_32_ORDINALS = dict(WSOCK32_ORDINALS)
WS2_32_ORDINALS.update({10: 'ioctlsocket', 11: 'inet_addr', 12: 'inet_ntoa'})
OLEAUT32_ORDINALS = {2: 'SysAllocString', 4: 'SysAllocStringLen', 6: 'SysFreeString', 7: 'SysStringLen',
                     8: 'VariantInit', 9: 'VariantClear'}
ORDINALS = {'wsock32.dll': WSOCK32_ORDINALS, 'ws2_32.dll': WS2_32_ORDINALS, 'oleaut32.dll': OLEAUT32_ORDINALS}

IMAGE_SCN_MEM_WRITE = 0x80000000

# Fonctions du CRT MSVC statique écrites en assembleur que le relèvement statique
# ne peut pas suivre (tables de sauts à indices négatifs ou masqués, chemins
# SSE/ERMS) : remplacées par la runtime (runtime/native.c), repérées ici par
# leurs premiers octets. memcpy et memmove partagent le même code (recouvrement
# géré) : memcpy.asm des CRT VS2010-VS2015, variantes cadre ebp ou esp.
CRT_NATIVES = [
    ('rt_native_win_memmove', 'WIN_MEMMOVE', re.compile(
        rb'(?:\x55\x8b\xec)?\x57\x56\x8b(?:\x75\x0c|\x74\x24\x10)\x8b(?:\x4d\x10|\x4c\x24\x14)'
        rb'\x8b(?:\x7d\x08|\x7c\x24\x0c)\x8b\xc1\x8b\xd1\x03\xc6\x3b\xfe\x76.\x3b\xf8(?:\x72|\x0f\x82)', re.S)),
]


def crt_natives(m):
    """{adresse: (fonction runtime, nom, octets attendus en hexadécimal)}."""
    found = {}
    for s in m.image.sections:
        if not (s['executable'] and s['size']):
            continue
        text = bytes(m.mapped[s['rva']:s['rva'] + s['size']])
        for function, name, pattern in CRT_NATIVES:
            for hit in pattern.finditer(text):
                found[m.base + s['rva'] + hit.start()] = (function, name, hit.group(0).hex())
    return found


def align(value, to=PAGE):
    return (value + to - 1) & ~(to - 1)


def all_exports(image):
    """{name: rva} plus {'#ordinal': rva} for every exported function (not forwarders)."""
    rva, size = image.directory(0)
    out = {}
    if not rva:
        return out
    base, function_count, name_count, functions, names, ordinals = struct.unpack_from('<IIIIII', image.mapped, rva + 16)
    for index in range(function_count):
        target = image.u32(functions + 4 * index)
        if target and not rva <= target < rva + size:
            out[f'#{base + index}'] = target
    for i in range(name_count):
        name = image.cstr(image.u32(names + 4 * i))
        target = image.u32(functions + 4 * image.u16(ordinals + 2 * i))
        if target and not rva <= target < rva + size:
            out[name] = target
    return out


def tls_directory(image):
    """IMAGE_TLS_DIRECTORY32 (addresses at the preferred ImageBase), or None."""
    rva, _ = image.directory(9)
    if not rva:
        return None
    start, end, index, callbacks, zero_fill, characteristics = struct.unpack_from('<IIIIII', image.mapped, rva)
    return dict(start=start, end=end, index=index, callbacks=callbacks, zero_fill=zero_fill,
                characteristics=characteristics)


class Module:
    def __init__(self, path, base, modid):
        self.path, self.base, self.modid = Path(path), base, modid
        self.image = PeImage(path)
        self.name = self.image.name
        self.key = self.name.lower()
        self.delta = (base - self.image.image_base) & 0xffffffff
        self.mapped = bytearray(self.image.mapped)
        self.exports = all_exports(self.image)

    def put32(self, rva, value):
        struct.pack_into('<I', self.mapped, rva, value & 0xffffffff)

    def u32(self, rva):
        return struct.unpack_from('<I', self.mapped, rva)[0]

    def rebase(self):
        for r in self.image.relocs:
            self.put32(r, self.u32(r) + self.delta)

    def va(self, preferred):
        """A VA at the preferred ImageBase -> the same place at our base."""
        return (preferred + self.delta) & 0xffffffff

    def executable(self, address):
        rva = address - self.base
        return any(s['executable'] and s['rva'] <= rva < s['rva'] + s['size'] for s in self.image.sections)

    def section_of(self, rva):
        return next((s for s in self.image.sections if s['rva'] <= rva < s['rva'] + max(s['size'], 1)), None)


def plan(paths, first=0x10000000, limit=0x21000000):
    """Consecutive bases from `first`, 64 KB aligned (Windows allocation granularity)."""
    out, base = [], first
    for path in paths:
        size = PeImage(path).image_size
        out.append((path, base))
        base = align(base + size, 0x10000)
    if base > limit:
        raise SystemExit(f'modules end at {base:#x}, above {limit:#x} (runtime guest mmap space)')
    return out


def write_container(path, module, loads):
    """ELF32 i386 container: ELF header, program headers, mapped image at
    FILE_OFFSET, then section headers and their string table."""
    sections = [s for s in module.image.sections if s['size']]
    names = b'\0.shstrtab\0'
    name_offsets = []
    for s in sections:
        name_offsets.append(len(names))
        names += (s['name'] or '.sect').encode('latin-1') + b'\0'
    image = bytes(module.mapped)
    shoff = align(FILE_OFFSET + len(image), 16)
    strtab_offset = shoff + 40 * (len(sections) + 2)
    phoff = 52
    header = struct.pack('<16sHHIIIIIHHHHHH', b'\x7fELF\x01\x01\x01' + b'\0' * 9, 3, 3, 1,
                         module.image.entry_rva, phoff, shoff, 0, 52, 32, len(loads), 40, len(sections) + 2,
                         len(sections) + 1)
    phdrs = b''.join(struct.pack('<8I', 1, load['off'], load['vaddr'] - module.base, load['vaddr'] - module.base,
                                 load['filesz'], load['memsz'], load['flags'], PAGE) for load in loads)
    assert phoff + len(phdrs) <= FILE_OFFSET, 'too many sections for the ELF header area'
    shdrs = struct.pack('<10I', *([0] * 10))
    for s, name_offset in zip(sections, name_offsets):
        flags = 2 | (4 if s['executable'] else 0) | (1 if s['flags'] & IMAGE_SCN_MEM_WRITE else 0)
        size = min(s['size'], module.image.image_size - s['rva'])
        shdrs += struct.pack('<10I', name_offset, 1, flags, s['rva'], FILE_OFFSET + s['rva'], size, 0, 0, 16, 0)
    shdrs += struct.pack('<10I', 1, 3, 0, 0, strtab_offset, len(names), 0, 0, 1, 0)
    with open(path, 'wb') as f:
        f.write(header + phdrs)
        f.write(b'\0' * (FILE_OFFSET - len(header) - len(phdrs)))
        f.write(image)
        f.write(b'\0' * (shoff - FILE_OFFSET - len(image)))
        f.write(shdrs)
        f.write(names)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--out', required=True)
    ap.add_argument('--program', default='launcher.dll', help='module whose LauncherMain starts the game')
    ap.add_argument('mods', nargs='+', help='path.dll@0xBASE, in load order')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    mods = []
    for i, spec in enumerate(a.mods):
        p, b = spec.rsplit('@', 1)
        mods.append(Module(p, int(b, 16), i + 1))
    by_key = {m.key: m for m in mods}

    imports, order = {}, []

    def thunk(name):
        if name not in imports:
            imports[name] = THUNK_BASE + THUNK_STRIDE * len(order)
            order.append(name)
        return imports[name]

    layout = dict(format='pe', program=a.program, imports=None, modules=[], data_imports=[], copy_relocations=[])
    unresolved = []
    for m in mods:
        m.rebase()
        needed = []
        for dll, symbol, iat in m.image.imports:
            d = dll.lower()
            if d in by_key:
                target_module = by_key[d]
                if d not in needed:
                    needed.append(d)
                rva = target_module.exports.get(symbol)
                if rva is None:
                    unresolved.append(f'{m.name}: {dll}!{symbol}')
                    value = thunk(f'{d[:-4]}!{symbol}')
                else:
                    value = target_module.base + rva
            else:
                if symbol.startswith('#'):
                    symbol = ORDINALS.get(d, {}).get(int(symbol[1:]), symbol)
                stem = d[:-4] if d.endswith('.dll') else d
                value = thunk(symbol if d in HOST_BRIDGED else f'{stem}!{symbol}')
            m.put32(iat, value)
        # Le chargeur Windows ne laisse pas le champ ImageBase à l'adresse préférée.
        pe = struct.unpack_from('<I', m.mapped, 0x3c)[0]
        m.put32(pe + 24 + 28, m.base)

        loads = [dict(off=FILE_OFFSET, vaddr=m.base, filesz=align(m.image.headers_size),
                      memsz=align(m.image.headers_size), flags=4)]
        for s in m.image.sections:
            if not s['size']:
                continue
            size = min(align(s['size']), m.image.image_size - s['rva'])
            flags = 4 | (1 if s['executable'] else 0) | (2 if s['flags'] & IMAGE_SCN_MEM_WRITE else 0)
            loads.append(dict(off=FILE_OFFSET + s['rva'], vaddr=m.base + s['rva'], filesz=size, memsz=size,
                              flags=flags))
        image_path = os.path.abspath(os.path.join(a.out, m.name))
        write_container(image_path, m, loads)

        executable_sections = [s for s in m.image.sections if s['executable'] and s['size']]
        text = [m.base + min(s['rva'] for s in executable_sections),
                m.base + max(s['rva'] + s['size'] for s in executable_sections)]
        exports = {name: m.base + rva for name, rva in m.exports.items()}
        entries = {address for address in exports.values() if m.executable(address)}
        entry = m.base + m.image.entry_rva if m.image.entry_rva else 0
        if entry:
            entries.add(entry)
        tls = tls_directory(m.image)
        if tls:
            tls = {k: (m.va(v) if k in ('start', 'end', 'index', 'callbacks') and v else v) for k, v in tls.items()}
            callbacks, at = [], tls['callbacks']
            while at and m.u32(at - m.base):
                callbacks.append(m.u32(at - m.base))
                at += 4
            tls['callback_list'] = callbacks
            entries.update(callbacks)
        natives = crt_natives(m)
        entries.update(natives)
        # Pointeurs de code relogés (vtables, tables SEH, pointeurs de fonctions
        # en données ; dans le code : immédiats `push offset f` / `mov r, offset f`
        # et entrées de tables de switch) : racines, comme data_ptrs des modules
        # ELF. Le balayage linéaire du désassembleur se désynchronise souvent
        # derrière les tables de switch placées dans .text, si bien qu'une
        # fonction dont l'adresse n'est prise que par un immédiat ne serait pas
        # trouvée sinon. Exclues : les bases de tables (`[4*eax + T]`, T lui-même
        # relogé), qui sont des données.
        relocated = set(m.image.relocs)
        data_ptrs = set()
        for r in m.image.relocs:
            value = m.u32(r)
            if not m.executable(value):
                continue
            if m.executable(m.base + r):
                if (value - m.base) in relocated:
                    continue
                # Déplacement mémoire [disp32] ou [échelle*index + disp32] (ModRM
                # mod=00 r/m=101, ou SIB sans base) : une table, pas une fonction.
                modrm, sib = m.mapped[r - 2], m.mapped[r - 1]
                if (sib & 0xc7) == 0x05 or ((modrm & 0xc7) == 0x04 and (sib & 7) == 5):
                    continue
                # Entrée d'une table de switch dans .text (voisine relogée vers du
                # code) : cible interne que le relèvement résout avec la table.
                if any(n in relocated and m.executable(m.u32(n)) for n in (r - 4, r + 4)):
                    continue
            data_ptrs.add(value)
        names = {hex(address): name for name, address in exports.items() if not name.startswith('#')}
        if entry:
            names.setdefault(hex(entry), f'{m.name}!DllEntryPoint')
        layout['modules'].append(dict(
            name=m.name, modid=m.modid, base=m.base, image=image_path, gotplt=0, entry=entry,
            loads=loads, tls=None, init=0, fini=0, init_array=[], fini_array=[], text=text, plt=None,
            entries=sorted(entries), data_ptrs=sorted(data_ptrs), names=names, exports=exports,
            needed=[by_key[d].name for d in needed], rel_counts={'pe_highlow': len(m.image.relocs)},
            pe=dict(image_base=m.image.image_base, image_size=m.image.image_size, entry=entry, tls=tls,
                    headers_size=m.image.headers_size,
                    natives={hex(a): list(v) for a, v in sorted(natives.items())})))
        print(f'{m.name}: base {m.base:#x}, {len(entries)} entries, {len(data_ptrs)} code pointers in data, '
              f'{len(m.image.relocs)} relocations, imports {len(m.image.imports)}'
              + (f', {len(natives)} CRT natives' if natives else ''))
    layout['imports'] = [dict(name=n, addr=imports[n]) for n in order]
    if unresolved:
        print('unresolved imports between prepared modules (routed to shims):', *unresolved, sep='\n  ')
    with open(os.path.join(a.out, 'layout.json'), 'w') as f:
        json.dump(layout, f, indent=1)
    print(f'{len(order)} imports from system and host DLLs')


if __name__ == '__main__':
    main()
