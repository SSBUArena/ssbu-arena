"""(0.2.85) scripts/shared_gamedata.py RomImage: OpenSmash's layered romfs.cfg may name base / update NCAs OUTSIDE the OpenSmash
folder (its light install: the NCAs of an emulator's NAND, D:\\Games\\...\\user\\nand\\user\\Contents\\registered\\<id>.nca); Arena
code 11 refused them ("... is outside the OpenSmash folder"). Now they are read (read only) when they are regular files with no
link on their path, and the layer map checks them as the inside ones. Made-up files only, in a new folder of %TEMP%; nothing of the
player's is read or written, no game runs.

    python tests/shared_gamedata_outside_test.py

Checks:
  (a) inside only (as before): read, the image's bytes come from the inside file
  (b) one source outside the OpenSmash folder (a made-up NAND): read; the bytes behind the layer map come from it; it is unchanged
  (c) an outside source that does not exist: "missing"
  (d) the layer map itself outside: refused ("outside the OpenSmash folder")
  (e) a mods map: refused; a romfs.crypt that names none of the files is left over: not looked at (tests/shared_crypt_test.py reads through one)
  (f) an outside source behind a junction (or a symbolic link, if this PC lets us make one): refused ("link or junction")
  (g) an outside source that is a folder, not a file: refused
  (h) a network path (\\\\server\\share\\x.nca): refused without touching the network
  (i) the layer map still checks an outside source: a layer naming a source past the list is refused
"""
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, 'scripts'))
os.environ['SSBU_SHARED_STRICT'] = '1'
import shared_gamedata as sg  # noqa: E402

fails = 0


def check(what, ok):
    global fails
    print('%s %s' % ('ok  ' if ok else 'FAIL', what))
    if not ok:
        fails += 1


def write(p, b):
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, 'wb') as f:
        f.write(b)


def romfs_head():
    """a RomFS header (0x50 bytes: header size, then the tables' offsets / sizes) and 0x100 bytes of tables"""
    h = struct.pack('<10Q', 0x50, 0, 0, 0x50, 0x40, 0, 0, 0x90, 0x40, 0x100)
    return h + bytes(range(0x40)) + bytes(range(0x40, 0x80))


def make_os(base, name, outside_dir=None, map_outside=False, cfg_extra=None, layers=None, mods=False, crypt=False):
    """an OpenSmash-like folder: tools\\install_windowsmash.ps1, dump\\modules with romfs.cfg (layered), the map, and the sources:
    base.nca inside; update.nca inside or in outside_dir. Image: [0, 0xD0) from base.nca at 0, [0xD0, 0x1D0) from update.nca at 0x10."""
    root = os.path.join(base, name)
    mod = os.path.join(root, 'dump', 'modules')
    write(os.path.join(root, 'tools', 'install_windowsmash.ps1'), b'# made up\n')
    base_nca = os.path.join(mod, 'base.nca')
    write(base_nca, romfs_head())
    upd = os.path.join(outside_dir or mod, 'update.nca')
    upd_bytes = b'\0' * 0x10 + hashlib.sha256(b'update').digest() * 8
    if not os.path.exists(upd):
        write(upd, upd_bytes)
    lay = layers if layers is not None else [(0, 0, 0), (0xD0, 1, 0x10)]
    mp = os.path.join(base, name + '_outside_map', 'romfs_layers.bin') if map_outside else os.path.join(mod, 'romfs_layers.bin')
    d = sg.LAYER_MAGIC + struct.pack('<QII', 0x1D0, len(lay), 0) + b''.join(struct.pack('<QQII', at, off, src, 0) for at, src, off in lay)
    write(mp, d)
    if mods:
        mp_mods = os.path.join(mod, 'romfs_layers_mods.bin')
        write(mp_mods, d)
    lines = ['layered', mp_mods if mods else mp, base_nca, upd] + list(cfg_extra or [])
    write(os.path.join(mod, 'romfs.cfg'), ('\n'.join(lines) + '\n').encode('utf-8'))
    if crypt:
        write(os.path.join(mod, 'romfs.crypt'), b'x')
    return root, upd, upd_bytes


def refused(root, words):
    try:
        img = sg.RomImage(root)
        img.close()
        return False, 'read'
    except sg.NotUsable as e:
        return all(w in str(e) for w in words), str(e)


def main():
    base = tempfile.mkdtemp(prefix='ssbu_shared_outside_')
    try:
        # (a) inside only
        root, upd, ub = make_os(base, 'os_in')
        img = sg.RomImage(root)
        check('(a) inside only: read, header from base.nca', img.read(0, 8) == struct.pack('<Q', 0x50))
        check('(a) inside only: bytes past 0xD0 from update.nca', img.read(0xD0, 32) == ub[0x10:0x30])
        img.close()

        # (b) the update NCA outside (a made-up emulator NAND)
        nand = os.path.join(base, 'Games', 'emu', 'user', 'nand', 'user', 'Contents', 'registered')
        root, upd, ub = make_os(base, 'os_out', outside_dir=nand)
        check('(b) the source lies outside the OpenSmash folder', not sg.inside(upd, root))
        before = (os.path.getsize(upd), os.path.getmtime(upd), hashlib.sha256(open(upd, 'rb').read()).hexdigest())
        try:
            img = sg.RomImage(root)
            ok = img.read(0xD0, 64) == ub[0x10:0x50] and img.paths[1] == os.path.abspath(upd)
            img.close()
        except sg.NotUsable as e:
            ok = False
            print('     ', e)
        check('(b) outside source: read, the bytes behind the map come from it', ok)
        after = (os.path.getsize(upd), os.path.getmtime(upd), hashlib.sha256(open(upd, 'rb').read()).hexdigest())
        check('(b) outside source: unchanged (size, date, SHA-256)', before == after)

        # (c) outside and missing
        root, upd, _ = make_os(base, 'os_missing', outside_dir=os.path.join(base, 'nand_missing'))
        os.remove(upd)
        ok, why = refused(root, ['missing'])
        check('(c) outside source missing: refused (%s)' % why, ok)

        # (d) the layer map outside
        root, _, _ = make_os(base, 'os_mapout', map_outside=True)
        ok, why = refused(root, ['outside the OpenSmash folder'])
        check('(d) layer map outside: refused (%s)' % why, ok)

        # (e) mods map; romfs.crypt
        root, _, _ = make_os(base, 'os_mods', outside_dir=os.path.join(base, 'nand_mods'), mods=True)
        os.remove(os.path.join(root, 'dump', 'modules', 'romfs_layers.bin'))       # (no romfs_vanilla.cfg either: the mods cfg is read)
        ok, why = refused(root, ['mods map'])
        check('(e) mods map: refused (%s)' % why, ok)
        root, _, ub = make_os(base, 'os_crypt', outside_dir=os.path.join(base, 'nand_crypt'), crypt=True)
        img = sg.RomImage(root)
        check('(e) left-over romfs.crypt: read as without it', img.crypt is None and img.read(0xD0, 32) == ub[0x10:0x30])
        img.close()

        # (f) behind a junction (mklink /J needs no rights); a symbolic link to the file when this PC allows it
        real = os.path.join(base, 'nand_real')
        os.makedirs(real)
        with open(os.path.join(real, 'update.nca'), 'wb') as f:
            f.write(b'\0' * 0x10 + hashlib.sha256(b'update').digest() * 8)
        junc = os.path.join(base, 'nand_junction')
        made = subprocess.run(['cmd', '/c', 'mklink', '/J', junc, real], capture_output=True).returncode == 0 if os.name == 'nt' else False
        if not made:
            try:
                os.symlink(real, junc, target_is_directory=True)
                made = True
            except OSError:
                pass
        if made:
            root, _, _ = make_os(base, 'os_junc', outside_dir=junc)
            ok, why = refused(root, ['link or junction'])
            check('(f) outside source behind a junction: refused (%s)' % why, ok)
        else:
            check('(f) a junction could be made here', False)
        lnk_dir = os.path.join(base, 'nand_link')
        os.makedirs(lnk_dir)
        try:
            os.symlink(os.path.join(real, 'update.nca'), os.path.join(lnk_dir, 'update.nca'))
            root, _, _ = make_os(base, 'os_symlink', outside_dir=lnk_dir)
            ok, why = refused(root, ['link or junction'])
            check('(f) outside source that is a symbolic link: refused (%s)' % why, ok)
        except OSError:
            print('skip (f) symbolic link to a file: this PC does not let a normal user make one')

        # (g) a folder, not a file
        dir_src = os.path.join(base, 'nand_dir')
        os.makedirs(os.path.join(dir_src, 'update.nca'))
        root, _, _ = make_os(base, 'os_dir', outside_dir=dir_src)
        ok, why = refused(root, ['not a regular file'])
        check('(g) outside source that is a folder: refused (%s)' % why, ok)

        # (h) a network path (never opened)
        root, _, _ = make_os(base, 'os_unc', cfg_extra=[r'\\made-up-server\share\update2.nca'])
        ok, why = refused(root, ['network or device path'])
        check('(h) network path: refused (%s)' % why, ok)

        # (i) the map's checks still apply to an outside source: a layer names source 2 of 2
        root, _, _ = make_os(base, 'os_badmap', outside_dir=os.path.join(base, 'nand_badmap'), layers=[(0, 0, 0), (0xD0, 2, 0x10)])
        ok, why = refused(root, ['names source 2 of 2'])
        check('(i) layer map naming a source past the list (outside case): refused (%s)' % why, ok)
    finally:
        for d in ('nand_junction',):            # the junction first (rmtree must not walk into it)
            p = os.path.join(base, d)
            if os.path.lexists(p):
                try:
                    os.rmdir(p) if os.name == 'nt' else os.unlink(p)
                except OSError:
                    os.unlink(p)
        shutil.rmtree(base, ignore_errors=True)
    print('%d failure(s)' % fails)
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
