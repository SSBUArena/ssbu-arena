#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The launcher's replay viewer draws the game's own fighters and stages under the hit boxes. This tool makes what it reads from
YOUR data.arc, into build/replay_assets: game content, never in this repository and never uploaded. Made per replay, only what is
missing: the models of its fighters and stage and the animations its fighters really use.

    python tools/replay/replay_assets.py --arc <data.arc> --out <build>/replay_assets --replay <file.ssbv>

<fighter>_c<NN>_v5/model.rvm  bones, meshes, skinning (layout: write_model), tex<N>.png; materials.txt: each mesh's material, in order
<fighter>_m5/<motion hash>.rva   one motion's bone tracks, the meshes it switches and the eyes' iris movement (layout: write_motion)
stage3_<id>[_f<form>]/model.rvm   the stage's playable parts, already placed (no bones); platforms.txt: the parts placed each frame on the recorded lines;
                              forms.txt: the parts of each transformation
replays5/<replay name>.txt    what the launcher loads: one line "fighter <index> <model folder> <motions folder> <scale>" per fighter,
                              "extra <index> <recorded slot> <model folder> <motions folder> <scale>" per other body of a fighter (Nana), "stage <folder>"
                              "object <cat> <kind> <name> [<model folder> <motions folder> <scale>]" per kind of weapon or item of the file (version 3)
obj_<name>[_c<NN>]_v5/, obj_<name>_m5/   a weapon's or an item's model and motions (the same layouts); no model of its own: only the name in the list
(the _v5 / _m5 / stage3 / replays5 names: files made by an older version are not read, an older launcher keeps its own. _v5: the eyes'
iris moves (the materials' CustomVector31 tracks, EyeL / EyeR). _v4: the eyes'
second layer (the iris), the meshes whose only colour map is Texture5 (Game & Watch), the shown-by-default meshes from the fighter's
wait motion)
"""
import argparse
import hashlib
import io
import os
import struct
import sys
import zlib

import numpy as np

VM, MM, LIST = '_v5', '_m5', 'replays5'      # the made files' versions (model folders, motion folders, the lists)

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools', 'nro'))
sys.path.insert(0, os.path.join(ROOT, 'tools', 'stages'))
sys.path.insert(0, os.path.join(ROOT, 'tools', 'replay'))
sys.path.insert(0, os.path.join(ROOT, 'fighter_sdk', 'tools'))

M40 = 0xffffffffff
TEX_MAX = 512                # textures are made smaller than this: a replay's fighter is small on the screen
TEX_PARAM, TEX_BAKED = 0x5c, 0x61   # the material's colour map: Texture0, and Texture5 on the stages whose maps are baked (elsewhere it is a glow)
TEX_LAYER2 = 0x5d                   # Texture1: the colour map's second layer, drawn over it with its alpha on the uvSet coordinates (the eyes' iris)
BAKED_STAGES = ('battlefield', 'battlefield_s', 'end')
FIGHTERS = '''mario donkey link samus samusd yoshi kirby fox pikachu luigi ness captain purin peach daisy koopa popo nana sheik zelda
mariod pichu falco marth lucina younglink ganon mewtwo roy chrom gamewatch metaknight pit pitb szerosuit wario snake ike pzenigame
pfushigisou plizardon diddy lucas sonic dedede pikmin lucario robot toonlink wolf murabito rockman wiifit rosetta littlemac gekkouga
palutena pacman reflet shulk koopajr duckhunt ryu ken cloud kamui bayonetta inkling ridley simon richter krool shizue gaogaen packun
jack brave buddy dolly master tantan pickel edge eflame elight demon trail miifighter miiswordsman miigunner'''.split()
# a select screen's entry that is not one fighter's folder (ui_chara -> the folders)
UI_FOLDER = {'ice_climber': 'popo', 'eflame_first': 'eflame', 'elight_first': 'elight', 'eflame_only': 'eflame', 'elight_only': 'elight', 'element': 'eflame', 'pfushigisou': 'pfushigisou',
             'ptrainer': 'pzenigame', 'ptrainer_low': 'pzenigame'}
# a player with more bodies, each with a recorded slot of its own: the folders of its other slots, in the order the game makes them
OTHER_BODIES = {'popo': ['nana'], 'eflame': ['elight'], 'elight': ['eflame'], 'pzenigame': ['pfushigisou', 'plizardon'], 'pfushigisou': ['plizardon', 'pzenigame'], 'plizardon': ['pzenigame', 'pfushigisou']}


def hash40(s):
    return (len(s) << 32) | zlib.crc32(s.lower().encode())


class Files:
    """the files of one folder of the archive, by name hash"""

    def __init__(self, arc, tree, group, folder):
        """a fighter's files are kept in the archive by colour (the group "fighter/<name>/c<NN>"), each with its folder as its parent"""
        self.arc, self.names = arc, {}
        key, parent = hash40(group), hash40(folder + '/')
        if key not in tree.dirs:
            return

        def walk(d):
            for f in tree.files(d):
                if f['parent'] == parent:
                    self.names[f['name']] = f['pi']
            for c in tree.children(d):
                walk(c)
        walk(tree.dirinfo(tree.dirs[key]))

    def get(self, name):
        pi = self.names.get(hash40(name) if isinstance(name, str) else name)
        if pi is None:
            return None
        try:
            return bytes(self.arc.read(self.arc.file_record(pi)))
        except Exception as e:                    # (records of the archive that hold no frame of their own: as a file that is not there)
            print('file %x: %s' % (hash40(name) if isinstance(name, str) else name, e))
            return None


# ------------------------------------------------------------------ textures
def texture_png(data, out_path, shader=''):
    from brawl import nutexb
    from PIL import Image
    f = nutexb.read_footer(data)
    w, h, fmt = f['width'], f['height'], f['format']
    bc = {0x80: (1, 8), 0x85: (1, 8), 0xa0: (3, 16), 0xa5: (3, 16), 0xb0: (4, 8), 0xb5: (4, 8), 0xc0: (5, 16), 0xc5: (5, 16),
          0xe0: (7, 16), 0xe5: (7, 16)}.get(fmt)
    if bc:
        bw, bh = (w + 3) // 4, (h + 3) // 4
        raw = nutexb.swizzle(data, bw, bh, bc[1], to_linear=True)
        im = Image.frombytes('RGBA', (bw * 4, bh * 4), bytes(raw[:bw * bh * bc[1]]), 'bcn', bc[0]).crop((0, 0, w, h))
    elif fmt in (0x00, 0x01, 0x04, 0x05, 0x06, 0x07) or fmt in (0x50, 0x55):
        raw = nutexb.swizzle(data, w, h, 4, to_linear=True)
        im = Image.frombytes('RGBA', (w, h), bytes(raw[:w * h * 4]))
    else:
        return False
    if max(im.size) > TEX_MAX:
        k = TEX_MAX / max(im.size)
        im = im.resize((max(1, int(im.width * k)), max(1, int(im.height * k))), Image.BILINEAR)
    if shader.endswith('_opaque') or 'alpha' not in shader:     # the alpha of an opaque material's map is not transparency
        im = im.convert('RGB')
    im.save(out_path)
    return True


# ------------------------------------------------------------------ meshes
def read_attr(vb, o, at, n):
    stride = o['stride%d' % at['buffer_index']]
    base = o['vb%d_offset' % at['buffer_index']] + at['buffer_offset']
    t = at['data_type']
    dt, comps = {0: ('<f4', 3), 4: ('<f4', 2), 5: ('<f2', 4), 8: ('<f2', 2), 9: ('<f2', 2), 2: ('<u1', 4)}[t]
    return np.ndarray((n, comps), dtype=dt, buffer=vb, offset=base, strides=(stride, np.dtype(dt).itemsize)).astype('<f4')


# (the meshes the game shows until an expression script says otherwise: the replay has no expressions)
FACE_DEFAULT = ('_Eye', '_FaceN', '_FaceNMClose')


def visible_default(full, short):
    return '_VIS_' not in full or full.endswith('_VIS_O_OBJ_NSCShape') or short.endswith(FACE_DEFAULT)      # (_NSC: Steve's body)


def short_name(n):
    """the mesh's name as the motions' visibility tracks call it: what is before _VIS_ (the names go on in many ways after it:
    _VIS_O_OBJShape, _VIS_O_OBJ_O_NOSORT_FARShape (Cloud, Bayonetta, Game & Watch ... 19 fighters), _VIS_O_OBJShape_t_t (Hero) ...)"""
    if '_VIS_' in n:
        return n[:n.index('_VIS_')]
    for s in ('_VIS_O_OBJ_NSCShape', '_VIS_O_OBJShape', '_O_OBJShape', 'Shape'):
        if n.endswith(s):
            return n[:-len(s)]
    return n


def additive(mat):
    """a material added to the picture (glows, lights): its black is not drawn in the game, here it would be (the viewer has no additive drawing)"""
    for p in mat['attributes']:
        if p['param_id'] == 0x118 and p['param'][0] == 0x11:
            return struct.unpack_from('<I', p['param'][1], 8)[0] == 1
    return False


def mesh_data(files, baked=False, fighter=False):
    """fighter (fighters, weapons, items): a material with no Texture0 but a Texture5 is drawn with that one (Game & Watch's black body,
    Pac-Man's ghosts: of the nested shells of one mesh drawn that way, the innermost: Game & Watch's black body inside its grey rims), and a material with a Texture1
    (the eyes: the iris over the white) gives a second mesh, its layer: 'layer' set, the uvSet coordinates, the texture with its alpha"""
    from brawl import ssbh
    _m, _v, mesh = ssbh.parse(files.get('model.numshb'))
    _m, _v, modl = ssbh.parse(files.get('model.numdlb'))
    _m, _v, matl = ssbh.parse(files.get('model.numatb'))
    mats = {e['label']: e for e in matl['entries']}
    mat_of = {(e['mesh_name'], e['subindex']): e['material_label'] for e in modl['entries']}
    rig = {(r['mesh_name'], r['subindex']): r for r in mesh['rigging']}
    vb = [v['data'] for v in mesh['vertex_buffers']]
    ib = mesh['index_buffer']
    out, layers = [], []
    for o in mesh['objects']:
        key = (o['name'], o['subindex'])
        mat = mats.get(mat_of.get(key))
        if mat is None or additive(mat):
            continue
        maps = {p['param_id']: p['param'][1] for p in mat['attributes'] if p['param'][0] == 0xB}
        tex = next((maps[k] for k in ((TEX_PARAM, TEX_BAKED) if baked else (TEX_PARAM,)) if k in maps and not maps[k].startswith('#')), None)
        glow = False
        if tex is None and fighter and TEX_BAKED in maps and not maps[TEX_BAKED].startswith('#'):
            tex, glow = maps[TEX_BAKED], True
        layer2 = maps.get(TEX_LAYER2) if fighter and tex and TEX_LAYER2 in maps and not maps[TEX_LAYER2].startswith('#') else None
        attrs = {}
        for at in o['attributes']:
            names = [x['name'] for x in at['attribute_names']]
            attrs.setdefault(at['usage'], {})[names[0] if names else at['name']] = at
        n = o['vertex_count']
        pos_at = next(iter(attrs[0].values()))
        pos = read_attr(vb[pos_at['buffer_index']], o, pos_at, n)
        nor_at = next(iter(attrs[1].values()))
        nor = read_attr(vb[nor_at['buffer_index']], o, nor_at, n)[:, :3]
        uv_at = attrs.get(4, {}).get('map1') or next(iter(attrs.get(4, {}).values()), None)
        uv = read_attr(vb[uv_at['buffer_index']], o, uv_at, n) if uv_at else np.zeros((n, 2), '<f4')
        fmt = 'H' if o['draw_element_type'] == 0 else 'I'
        idx = np.frombuffer(ib, dtype='<' + ('u2' if fmt == 'H' else 'u4'), count=o['vertex_index_count'], offset=o['index_buffer_offset'])
        out.append(dict(name=short_name(o['name']), default=visible_default(o['name'], short_name(o['name'])), material=mat['label'], shader=mat['shader_label'], tex=tex, pos=pos, nor=nor, uv=uv, idx=idx.astype('<u4'),
                        parent=o['parent_bone_name'], rig=rig.get(key), glow=glow))
        if layer2:
            uv2_at = attrs.get(4, {}).get('uvSet') or uv_at
            uv2 = read_attr(vb[uv2_at['buffer_index']], o, uv2_at, n) if uv2_at else uv
            layers.append(dict(out[-1], tex=layer2, shader=mat['shader_label'] + '_alpha', uv=uv2, layer=True, pos=pos.copy(), nor=nor.copy()))
    # (the Texture5-only meshes: one per mesh name, the smallest of its shells)
    inner = {}
    for m in out:
        if m.get('glow'):
            size = float(np.prod(m['pos'].max(axis=0) - m['pos'].min(axis=0) + 1e-3))
            if m['name'] not in inner or size < inner[m['name']][0]:
                inner[m['name']] = (size, id(m))
    out = [m for m in out if not m.get('glow') or inner[m['name']][1] == id(m)]
    return out + layers      # (the layers last: drawn after what they cover)


def write_model(path, bones, meshes, tex_names):
    """u32 'RVM2'; u32 bones, then per bone: i32 parent, 16 f local (rows), 16 f inverse world (rows);
    u32 textures, then per texture: u16 length, name; u32 vis names, then each: u16 length, name;
    u32 meshes, then per mesh: i32 texture, i32 vis name (-1 none), i32 flags (1 shown by default, 2 a layer: drawn over the mesh under it with
    its texture's alpha, the texture not repeated), u32 verts, u32 indices, 3f pos[], 3f normal[], 2f uv[],
    u8 bones[4][], f weights[4][] (per vertex), u32 index[]. Bone matrices: translation in the last row."""
    with open(path + '.tmp', 'wb') as f:
        f.write(b'RVM2')
        f.write(struct.pack('<I', len(bones)))
        for b in bones:
            f.write(struct.pack('<i', b['parent']))
            f.write(b['local'])
            f.write(b['inv'])
        f.write(struct.pack('<I', len(tex_names)))
        for t in tex_names:
            e = t.encode()
            f.write(struct.pack('<H', len(e)) + e)
        vis = sorted(set(m['name'] for m in meshes))
        f.write(struct.pack('<I', len(vis)))
        for t in vis:
            e = t.encode()
            f.write(struct.pack('<H', len(e)) + e)
        f.write(struct.pack('<I', len(meshes)))
        for m in meshes:
            f.write(struct.pack('<iiiII', m['tex_i'], vis.index(m['name']), (1 if m.get('default', True) else 0) | (2 if m.get('layer') else 0), len(m['pos']), len(m['idx'])))
            f.write(m['pos'].tobytes())
            f.write(m['nor'].tobytes())
            f.write(m['uv'].tobytes())
            f.write(m['skin_b'].tobytes())
            f.write(m['skin_w'].tobytes())
            f.write(m['idx'].tobytes())
    os.replace(path + '.tmp', path)


def skinning(m, bone_of, n):
    """per vertex up to 4 bones and weights, the heaviest ones, weights adding up to 1"""
    bi = np.zeros((n, 4), 'u1')
    bw = np.zeros((n, 4), '<f4')
    rig = m['rig']
    if rig and rig['buffers']:
        for b in rig['buffers']:
            i = bone_of.get(b['bone_name'])
            if i is None:
                continue
            k = len(b['data']) // 6
            rec = np.frombuffer(b['data'], dtype=np.dtype([('v', '<u2'), ('w', '<f4')]), count=k)
            for v, w in zip(rec['v'], rec['w']):
                j = int(np.argmin(bw[v]))
                if w > bw[v][j]:
                    bw[v][j], bi[v][j] = w, i
        s = bw.sum(axis=1, keepdims=True)
        s[s == 0] = 1
        bw /= s
    else:
        bi[:, 0] = bone_of.get(m['parent'], 0)
        bw[:, 0] = 1
    return bi, bw


def make_fighter(arc, tree, fighter, colour, out):
    from brawl import ssbh
    d = os.path.join(out, '%s_c%02d%s' % (fighter, colour, VM))
    if os.path.exists(os.path.join(d, 'model.rvm')):
        return 0
    files = Files(arc, tree, 'fighter/%s/c%02d' % (fighter, colour), 'fighter/%s/model/body/c%02d' % (fighter, colour))
    if files.get('model.numshb') is None:
        print('no model of', fighter, colour)
        return 0
    return write_files_model(files, d, wait_visibility(arc, tree, fighter))


def wait_visibility(arc, tree, fighter):
    """the meshes a fighter shows standing (its wait motion's visibility at frame 0): what a motion without a track for a mesh keeps
    (the game keeps the last state; the replay draws each frame on its own, the standing one is the nearest to it). {} if none"""
    from brawl import ssbh
    try:
        files = Files(arc, tree, 'fighter/%s/c00' % fighter, 'fighter/%s/motion/body/c00' % fighter)
        listed = files.get('motion_list.bin')
        r = motion_rows(listed).get(hash40('wait') & M40) if listed else None
        data = files.get(r[0] & M40) if r else None
        if data is None:
            return {}
        _m, _v, anim = ssbh.parse(data)
        vis = {}
        for g in anim['groups']:
            if g['type'] != 2:
                continue
            for node in g['nodes']:
                t = node['tracks'][0]
                b = bool_track(anim['buffer'][t['data_offset']:t['data_offset'] + t['data_size']], t['flags'], t['frame_count'])
                if b:
                    vis[node['name']] = b[0]
        return vis
    except Exception as e:
        print('wait visibility', fighter, e)
        return {}


def write_files_model(files, d, shown=None):
    """one model's files of the archive -> model.rvm, tex<N>.png, names.txt in d. shown: mesh name -> shown by default (wait_visibility)"""
    from brawl import ssbh
    os.makedirs(d, exist_ok=True)
    skl = files.get('model.nusktb')
    if skl is None:                           # (a thing without bones)
        ident = np.eye(4, dtype='<f4').tobytes()
        sk = dict(bone_entries=[dict(parent=-1, name='root')], local=[ident], inv_world=[ident], world=[ident])
    else:
        _m, _v, sk = ssbh.parse(skl)
    bones = [dict(parent=b['parent'], name=b['name'], local=sk['local'][i], inv=sk['inv_world'][i]) for i, b in enumerate(sk['bone_entries'])]
    bone_of = {b['name']: i for i, b in enumerate(bones)}
    meshes = mesh_data(files, fighter=True)
    for m in meshes:
        if shown and m['name'] in shown:
            m['default'] = shown[m['name']]
    tex_names = []
    for m in meshes:
        m['tex_i'] = -1
        if m['tex']:
            name = m['tex'] + ('|layer' if m.get('layer') else '')      # (a layer's texture keeps its alpha: a file of its own)
            if name not in tex_names:
                data = files.get(m['tex'] + '.nutexb')
                ok = False
                if data:
                    try:
                        ok = texture_png(data, os.path.join(d, 'tex%d.png' % len(tex_names)), m['shader'])
                    except Exception as e:
                        print('texture', name, e)
                if ok:
                    tex_names.append(name)
            if name in tex_names:
                m['tex_i'] = tex_names.index(name)
        if m['parent'] in bone_of and not (m['rig'] and m['rig']['buffers']):
            # a mesh on one bone (eyes, things in the hands) has its vertices relative to that bone: to the model's place at rest, like the others
            w = np.array(struct.unpack('<16f', sk['world'][bone_of[m['parent']]]), '<f4').reshape(4, 4)
            m['pos'] = (m['pos'].dot(w[:3, :3]) + w[3, :3]).astype('<f4')
            m['nor'] = m['nor'].dot(w[:3, :3]).astype('<f4')
        if m.get('layer'):                       # (a little out of the mesh under it, along its normals: no fight over the same depth)
            m['pos'] = (m['pos'] + m['nor'] * 0.015).astype('<f4')
        m['skin_b'], m['skin_w'] = skinning(m, bone_of, len(m['pos']))
    meshes = [m for m in meshes if m['tex_i'] >= 0]       # (without a colour map: glows and effects)
    write_model(os.path.join(d, 'model.rvm'), bones, meshes, tex_names)
    with open(os.path.join(d, 'materials.txt'), 'w') as f:      # (_v5: the eyes' iris movement is a material's track)
        f.write('\n'.join(m.get('material') or '' for m in meshes) + '\n')
    with open(os.path.join(d, 'names.txt'), 'w') as f:
        f.write('\n'.join(b['name'] for b in bones))
    return 1


# ------------------------------------------------------------------ motions
def decode_track(data, flags, frame_count):
    """like brawl.nuanmb.decode, on arrays: -> float array frames x 10 (scale 3, quaternion 4, translation 3), or None"""
    if flags == 0x201:
        return np.frombuffer(data, '<f4', 10, 0)[None, :].copy()
    if flags != 0x401:
        return None
    _u, fl, def_off, bpe, bit_off, frames = struct.unpack_from('<HHHHII', data, 0)
    rng = [struct.unpack_from('<ffQ', data, 16 + i * 16) for i in range(9)]
    d = struct.unpack_from('<10f', data, def_off)
    sk, has_r, has_t = fl & 3, (fl >> 2) & 1, (fl >> 3) & 1
    use = ([0, 1, 2] if sk == 1 else [0] if sk == 3 else []) + ([3, 4, 5] if has_r else []) + ([6, 7, 8] if has_t else [])
    use = [i for i in use if rng[i][2] > 0]
    if sum(rng[i][2] for i in use) + has_r != bpe or frames == 0:
        return None
    bits = np.unpackbits(np.frombuffer(data, 'u1', (frames * bpe + 7) // 8, bit_off), bitorder='little')[:frames * bpe].reshape(frames, bpe)
    vals = np.tile(np.array([d[0], d[1], d[2], d[3], d[4], d[5], d[7], d[8], d[9]], '<f8'), (frames, 1))
    p = 0
    for i in use:
        mn, mx, n = rng[i]
        n = int(n)
        raw = bits[:, p:p + n].astype('<f8').dot(2.0 ** np.arange(n))
        vals[:, i] = mn + (mx - mn) * raw / (2.0 ** n - 1)
        p += n
    if sk == 3:
        vals[:, 1] = vals[:, 2] = vals[:, 0]
    w = np.full(frames, d[6], '<f8')
    if has_r:
        w = np.sqrt(np.maximum(0.0, 1.0 - vals[:, 3] ** 2 - vals[:, 4] ** 2 - vals[:, 5] ** 2))
        w[bits[:, p] != 0] *= -1
    return np.column_stack((vals[:, 0:3], vals[:, 3:6], w, vals[:, 6:9])).astype('<f4')


def vec4_track(data, flags, frame_count):
    """a material's vector track (flags 0x?09): -> float array frames x 4, or None. 0x509 constant (4 floats); 0x409 compressed:
    u16, u16 flags, u16 default offset, u16 bits per frame, u32 bits offset, u32 frames, then 4 x (f32 min, f32 max, u64 bits)"""
    if flags & 0xff00 == 0x500:
        return np.frombuffer(data, '<f4', 4, 0)[None, :].copy()
    if flags & 0xff00 == 0x100:
        return np.frombuffer(data, '<f4', 4 * frame_count, 0).reshape(frame_count, 4).copy()
    if flags & 0xff00 != 0x400:
        return None
    _u, _f, def_off, bpe, bit_off, frames = struct.unpack_from('<HHHHII', data, 0)
    rng = [struct.unpack_from('<ffQ', data, 16 + i * 16) for i in range(4)]
    d = struct.unpack_from('<4f', data, def_off)
    if sum(r[2] for r in rng) != bpe or frames == 0:
        return None
    bits = np.unpackbits(np.frombuffer(data, 'u1', (frames * bpe + 7) // 8, bit_off), bitorder='little')[:frames * bpe].reshape(frames, bpe)
    vals = np.tile(np.array(d, '<f8'), (frames, 1))
    p = 0
    for i, (mn, mx, n) in enumerate(rng):
        n = int(n)
        if n:
            raw = bits[:, p:p + n].astype('<f8').dot(2.0 ** np.arange(n))
            vals[:, i] = mn + (mx - mn) * raw / (2.0 ** n - 1)
            p += n
    return vals.astype('<f4')


def bool_track(data, flags, count):
    if flags & 0xff00 == 0x500:
        return [bool(data[0])]
    if flags & 0xff00 == 0x100:
        return [bool(x) for x in data[:count]]
    if flags & 0xff00 == 0x400:
        _u, _f, _d, bpe, off, frames = struct.unpack_from('<HHHHII', data, 0)
        if bpe == 1:
            b = np.unpackbits(np.frombuffer(data, 'u1', (frames + 7) // 8, off), bitorder='little')[:frames]
            return [bool(x) for x in b]
    return None


def write_motion(path, anim, bone_of):
    """u32 'RVA1', f32 last frame, u32 tracks, then per track: u16 bone, u16 frames, f[frames][10] (scale, quaternion xyzw, translation);
    u32 vis tracks, then per track: u16 length, name, u16 frames, u8[frames]; (_m5) u32 material tracks, then per track: u16 length,
    material name, u16 frames, f[frames][4] (CustomVector31: the eyes' iris movement). A bone without a track keeps its local matrix."""
    tracks, vis, mats = [], [], []
    for g in anim['groups']:
        if g['type'] == 4:                       # (_v5) materials: the eyes' iris movement (CustomVector31)
            for node in g['nodes']:
                for t in node['tracks']:
                    if t.get('name') != 'CustomVector31':
                        continue
                    a = vec4_track(anim['buffer'][t['data_offset']:t['data_offset'] + t['data_size']], t['flags'], t['frame_count'])
                    if a is not None and len(a):
                        mats.append((node['name'], a))
            continue
        for node in g['nodes']:
            t = node['tracks'][0]
            data = anim['buffer'][t['data_offset']:t['data_offset'] + t['data_size']]
            if g['type'] == 1 and node['name'] in bone_of:
                a = decode_track(data, t['flags'], t['frame_count'])
                if a is not None:
                    tracks.append((bone_of[node['name']], a))
            elif g['type'] == 2:
                b = bool_track(data, t['flags'], t['frame_count'])
                if b:
                    vis.append((node['name'], b))
    with open(path + '.tmp', 'wb') as f:
        f.write(b'RVA1' + struct.pack('<fI', anim['final_frame_index'], len(tracks)))
        for bone, a in tracks:
            f.write(struct.pack('<HH', bone, len(a)))
            f.write(a.tobytes())
        f.write(struct.pack('<I', len(vis)))
        for name, b in vis:
            e = name.encode()
            f.write(struct.pack('<H', len(e)) + e + struct.pack('<H', len(b)) + bytes(1 if x else 0 for x in b))
        f.write(struct.pack('<I', len(mats)))      # (_m5) per material: u16 length, name, u16 frames, f[frames][4] (CustomVector31)
        for name, a in mats:
            e = name.encode()
            f.write(struct.pack('<H', len(e)) + e + struct.pack('<H', len(a)) + a.tobytes())
    os.replace(path + '.tmp', path)


def make_motions(arc, tree, fighter, motions, out):
    d = os.path.join(out, fighter + MM)
    os.makedirs(d, exist_ok=True)
    missing = [m for m in motions if not os.path.exists(os.path.join(d, '%010x.rva' % (m & M40)))]
    if not missing:
        return 0
    files = Files(arc, tree, 'fighter/%s/c00' % fighter, 'fighter/%s/motion/body/c00' % fighter)
    model = Files(arc, tree, 'fighter/%s/c00' % fighter, 'fighter/%s/model/body/c00' % fighter)
    return write_files_motions(files, model, missing, d)


def motion_rows(data):
    """motion_list.bin (layout: fighter_sdk/tools/brawl/motion_list.py; weapons' rows have a shorter tail): motion -> its animation files"""
    rows = {}
    count = struct.unpack_from('<Q', data, 16)[0]
    p = 24
    for _ in range(count):
        key, _game, _fl, _bl, n, tail = struct.unpack_from('<QQHBBI', data, p)
        p += 24
        rows[key & M40] = struct.unpack_from('<%dQ' % n, data, p)
        p += 8 * n + (n + 3) // 4 * 4 + tail
    return rows


def write_files_motions(files, model, missing, d):
    from brawl import ssbh
    listed = files.get('motion_list.bin')
    if listed is None:
        return 0
    rows = motion_rows(listed)
    skl = model.get('model.nusktb')
    if skl is None:
        bone_of = {}
    else:
        _m, _v, sk = ssbh.parse(skl)
        bone_of = {b['name']: i for i, b in enumerate(sk['bone_entries'])}
    made = 0
    for m in missing:
        p = os.path.join(d, '%010x.rva' % (m & M40))
        r = rows.get(m & M40)
        try:
            data = files.get(r[0] & M40) if r else None
            if data is None:
                open(p, 'wb').close()          # this motion has no animation: known, not asked for again
                continue
            _m, _v, anim = ssbh.parse(data)
            write_motion(p, anim, bone_of)
            made += 1
        except Exception as e:
            print('motion %x: %s' % (m, e))
            open(p, 'wb').close()
    return made


# ------------------------------------------------------------------ stages
# parts the replay does not draw: Final Destination's platforms (its other forms). Town and City's: its platforms are placed apart (PLATFORMS).
HIDE_PARTS = {'poke_stadium2': {0x120e6baab0},
              'end': {0x1368726318, 0x12bf759851},
              'animal_city': {0x1ae09d28b4, 0x148ecbe207, 0x1aa41a6c97, 0x17dd05cb48, 0x11497b1b16}}
MOVING_PART = {'animal_village': 0x1324f918c0}        # the platform that moves: placed each frame on the recorded lines (moving.txt)
# the part with a stage's several platforms: each one's meshes, by the name they start with, placed each frame on its recorded line (platforms.txt)
PLATFORMS = {'animal_city': (0x1126d56e9b, {'city_L': 'city_L', 'city_R': 'city_R', 'village_L': 'village_L', 'village_C': 'village_C', 'village_R': 'village_R'})}      # (the leaves: cut-outs, not drawn)
# the parts of a stage's transformations (forms.txt): the viewer shows the one the recorded lines of the frame say (ReplayScene.StageForm)
STAGE_FORMS = {'poke_stadium2': {0x12963e23fa: 'normal', 0x1249ee0a19: 'normal', 0x16fe6c4fcf: 'electric', 0x10555db0c9: 'electric', 0x102ac7e828: 'ice', 0x103bc02e8b: 'ground',
                                 0x10ca9cd1a3: 'flying', 0x14d5ce671a: 'flying', 0x121e829983: 'flying', 0x12db03f4fe: 'ground'}}
FORM_DIR = {0: 'normal', 1: 'battle', 2: 'end'}       # the stage's form in the match's record -> its models
STAGE_FOLDER = {'battle_field': 'battlefield', 'battle_field_s': 'battlefield_s', 'end': 'end', 'poke_stadium2': 'poke_stadium2', 'animal_village': 'animal_village',
                'animal_city': 'animal_city'}
HIDE_MESH = ('inkmesh', 'shadow', 'castshadow')       # the ink of the Splatoon games' paint, shadow casters


def stage_folder(stage, form):
    return 'stage3_%s' % stage + ('_f%d' % form if form else '')


def make_stage(arc, tree, stage, out, form=0):
    from brawl import ssbh
    import extract_backgrounds as eb
    d = os.path.join(out, stage_folder(stage, form))
    if os.path.exists(os.path.join(d, 'model.rvm')) or stage not in eb.PLAYABLE:
        return 0
    key = hash40('stage/%s/%s/model' % (stage, FORM_DIR.get(form, 'normal')))
    if key not in tree.dirs:
        return 0
    os.makedirs(d, exist_ok=True)
    all_meshes, tex_names, moving, platforms, forms = [], [], None, {}, {}
    plat_part, plat_names = PLATFORMS.get(stage, (None, {})) if not form else (None, {})
    for part in tree.children(tree.dirinfo(tree.dirs[key])):
        if form:                                          # (the battlefield and final destination forms: see the size check below)
            if part['name'] == eb.TRANSITION:
                continue
        elif part['name'] != plat_part and (part['name'] not in eb.PLAYABLE[stage] or part['name'] == eb.TRANSITION or part['name'] in HIDE_PARTS.get(stage, ())):
            continue
        names = {}
        for f in tree.files(part):
            names[f['name']] = f['pi']
        files = Files.__new__(Files)
        files.arc, files.names = arc, names
        if files.get('model.numshb') is None:
            continue
        rows = {}
        bones = []
        skl = files.get('model.nusktb')
        if skl:
            _m, _v, sk = ssbh.parse(skl)
            world = {}
            for i, b in enumerate(sk['bone_entries']):
                world[b['name']] = np.array(struct.unpack('<16f', sk['world'][i]), '<f4').reshape(4, 4)
            rows = world
            bones = sk['bone_entries']
        for m in mesh_data(files, stage in BAKED_STAGES):
            if m['name'].lower().startswith(HIDE_MESH):
                continue
            if form and (np.abs(m['pos'][:, 0]).max() > 110 or np.abs(m['pos'][:, 2]).max() > 110):
                continue                                  # (these folders have no list of playable parts: what is around the fight is the background)
            m['tex_i'] = -1
            if m['tex']:
                u = m['tex']
                if u not in tex_names:
                    data = files.get(u + '.nutexb')
                    ok = False
                    if data:
                        try:
                            ok = texture_png(data, os.path.join(d, 'tex%d.png' % len(tex_names)), m['shader'])
                        except Exception as e:
                            print('texture', u, e)
                    if ok:
                        tex_names.append(u)
                if u in tex_names:
                    m['tex_i'] = tex_names.index(u)
            if part['name'] == plat_part:
                pass                                      # (a platform's meshes stay at the origin: placed on their line each frame)
            elif m['parent'] and m['parent'] in rows and not (m['rig'] and m['rig']['buffers']):
                w = rows[m['parent']]                     # a mesh parented to one bone: placed here, the file has no bones
                m['pos'] = (m['pos'].dot(w[:3, :3]) + w[3, :3]).astype('<f4')
                m['nor'] = m['nor'].dot(w[:3, :3]).astype('<f4')
            if m['tex_i'] < 0:                            # (without a colour map: lights, glows)
                continue
            m['skin_b'] = np.zeros((len(m['pos']), 4), 'u1')
            m['skin_w'] = np.zeros((len(m['pos']), 4), '<f4')
            m['skin_w'][:, 0] = 1
            plat = plat_names.get(next((n for n in plat_names if m['name'].startswith(n)), None)) if part['name'] == plat_part else None
            if part['name'] == plat_part and plat is None:
                continue
            m['name'] = 'stage%d' % len(all_meshes)
            all_meshes.append(m)
            if part['name'] == MOVING_PART.get(stage) and not form:
                moving = (moving or []) + [len(all_meshes) - 1]
            if plat:
                platforms.setdefault(plat, []).append(len(all_meshes) - 1)
            if not form and part['name'] in STAGE_FORMS.get(stage, ()):
                forms.setdefault(STAGE_FORMS[stage][part['name']], []).append(len(all_meshes) - 1)
    ident = np.eye(4, dtype='<f4').tobytes()
    write_model(os.path.join(d, 'model.rvm'), [dict(parent=-1, local=ident, inv=ident)], all_meshes, tex_names)
    if moving:
        pts = np.concatenate([all_meshes[i]['pos'] for i in moving])
        with open(os.path.join(d, 'moving.txt'), 'w') as f:
            f.write('%d %d %f %f' % (moving[0], len(moving), (pts[:, 0].min() + pts[:, 0].max()) / 2, pts[:, 1].max()))
    if forms:
        with open(os.path.join(d, 'forms.txt'), 'w') as f:
            for name, meshes in sorted(forms.items()):
                f.write(name + ' ' + ' '.join(str(i) for i in meshes) + '\n')
    if platforms:
        # (a platform's meshes are at the origin, its top a little over 0: "<name> <mesh> <mesh> ...", then the top)
        tops = np.concatenate([all_meshes[i]['pos'][:, 1] for v in platforms.values() for i in v])
        with open(os.path.join(d, 'platforms.txt'), 'w') as f:
            f.write('%f\n' % np.percentile(tops, 99))
            for name, meshes in sorted(platforms.items()):
                f.write(name + ' ' + ' '.join(str(i) for i in meshes) + '\n')
    return 1


# ------------------------------------------------------------------ weapons and items
def object_place(cat, kind):
    """-> the label, and for the archive: (group, model folder, motion folder) with %02d for the colour; None: only a label"""
    from replay_kinds import WEAPON_KIND, ITEM_KIND
    if cat == 1 and kind in WEAPON_KIND:
        n = WEAPON_KIND[kind].lower()
        f = next((f for f in sorted(FIGHTERS, key=len, reverse=True) if n.startswith(f + '_')), None)
        if f is None:
            return n, None
        w = n[len(f) + 1:]
        return n, ('fighter/%s/c%%02d' % f, 'fighter/%s/model/%s/c%%02d' % (f, w), 'fighter/%s/motion/%s/c00' % (f, w), 'fighter/%s/c00' % f)
    if cat == 4 and kind in ITEM_KIND:
        n = ITEM_KIND[kind].lower()
        return n, ('item/%s' % n, 'item/%s/model/body/c%%02d' % n, 'item/%s/motion/body/c00' % n, 'item/%s' % n)
    return ('projectile_%d' % kind if cat == 1 else 'item_%d' % kind if cat == 4 else 'object_%d' % kind), None


def make_object(arc, tree, cat, kind, colour, motions, out):
    """the line of the list for one kind; its files, what is missing of them"""
    name, place = object_place(cat, kind)
    label = {'pickelobject': 'steve_block'}.get(name, name)
    if place is None:
        return 'object %d %d %s' % (cat, kind, label)
    group, model, motion, group0 = place
    files = None
    for col in (colour, 0):
        g = group % col if '%' in group else group
        fl = Files(arc, tree, g, model % col)
        if fl.get('model.numshb') is not None:
            files, used = fl, col
            break
    if files is None:
        return 'object %d %d %s' % (cat, kind, label)
    d, md = 'obj_%s_c%02d%s' % (name, used, VM), 'obj_%s%s' % (name, MM)
    try:
        if not os.path.exists(os.path.join(out, d, 'model.rvm')):
            write_files_model(files, os.path.join(out, d))
        os.makedirs(os.path.join(out, md), exist_ok=True)
        missing = [m for m in motions if not os.path.exists(os.path.join(out, md, '%010x.rva' % (m & M40)))]
        if missing:
            write_files_motions(Files(arc, tree, group0, motion), files, missing, os.path.join(out, md))
    except Exception as e:
        print('object', name, e)
        return 'object %d %d %s' % (cat, kind, label)
    return 'object %d %d %s %s %s 1' % (cat, kind, label, d, md)


# ------------------------------------------------------------------ a replay's needs
def replay_needs(path):
    from ssbv import Ssbv
    with open(path, 'rb') as f:
        v = Ssbv(f.read())
    # (a fighter's main slot; files of the first test builds: 0xff, the slots are the fighters')
    fighters = [(f['ui_chara'] & M40, f['colour'], f['slot'] if f['slot'] != 0xff else i, f['entry']) for i, f in enumerate(v.fighters)]
    motions = {}
    for fr in v.frames:
        for slot, st in fr['f'].items():
            motions.setdefault(slot, set()).add(st['motion'])
    return v, fighters, motions


def scale_of(arc, tree, name, colour, slot, v, out):
    """the fighter's size in the game: the scale that puts its bones nearest the hurt boxes the game recorded (a fighter's model is
    drawn scaled by a parameter). Kept in the model's folder."""
    f = os.path.join(out, '%s_c%02d%s' % (name, colour, VM), 'scale.txt')
    if os.path.exists(f):
        return open(f).read().strip()
    from brawl import ssbh
    model = Files(arc, tree, 'fighter/%s/c%02d' % (name, colour), 'fighter/%s/model/body/c%02d' % (name, colour))
    _m, _v, sk = ssbh.parse(model.get('model.nusktb'))
    bones = [(b['parent'], np.array(struct.unpack('<16f', sk['local'][i])).reshape(4, 4)) for i, b in enumerate(sk['bone_entries'])]
    scales = np.arange(0.5, 2.01, 0.01)
    best, votes = {}, []
    frames = [fr for fr in v.frames if slot in fr['f'] and fr['f'][slot]['hurts']]
    for fr in frames[::max(1, len(frames) // 40)]:
        st = fr['f'][slot]
        tr = read_rva(os.path.join(out, name + MM, '%010x.rva' % (st['motion'] & M40)))
        if tr is None:
            continue
        B = bone_points(bones, tr, st['mf'])
        H = np.array([[h['x'], h['y']] for h in st['hurts']] + [[h['x2'], h['y2']] for h in st['hurts']])
        xs, ys = B[:, 2] * st['lr'], B[:, 1]
        errs = []
        for k in scales:
            P = np.column_stack((st['x'] + xs * k, st['y'] + ys * k))
            errs.append(np.median(np.sqrt(((H[:, None, :] - P[None, :, :]) ** 2).sum(axis=2)).min(axis=1)))
        votes.append(scales[int(np.argmin(errs))])
    s = '%.2f' % (np.median(votes) if votes else 1.0)
    with open(f, 'w') as fp:
        fp.write(s)
    return s


def read_rva(path):
    if not os.path.exists(path) or os.path.getsize(path) < 12:
        return None
    d = open(path, 'rb').read()
    _last, nt = struct.unpack_from('<fI', d, 4)
    o, tr = 12, {}
    for _ in range(nt):
        b, f = struct.unpack_from('<HH', d, o)
        o += 4
        tr[b] = np.frombuffer(d, '<f4', f * 10, o).reshape(f, 10)
        o += f * 40
    return tr


def bone_points(bones, tr, frame):
    W = [None] * len(bones)

    def world(i):
        if W[i] is None:
            par, loc = bones[i]
            if i in tr:
                a = tr[i][min(max(int(frame), 0), len(tr[i]) - 1)].astype('f8')
                x, y, z, w = a[3:7]
                m = np.eye(4)
                m[:3, :3] = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w)], [2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w)],
                                      [2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y)]]) * a[:3, None]
                m[3, :3] = a[7:10]
                if par < 0:
                    m[3, :3] = 0
            else:
                m = loc
            W[i] = m if par < 0 else m.dot(world(par))
        return W[i]
    return np.array([world(i)[3, :3] for i in range(len(bones))])


def fighter_of(ui40):
    names = {hash40('ui_chara_' + f): f for f in FIGHTERS}
    names.update({hash40('ui_chara_' + k): v for k, v in UI_FOLDER.items()})
    return names.get(ui40)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--arc', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--replay', required=True)
    a = ap.parse_args()
    os.environ['SSBU_ARC'] = a.arc
    import arc_extract as ax
    import extract_backgrounds as eb
    arc = ax.Arc(a.arc)
    tree = eb.Tree(arc)
    os.makedirs(a.out, exist_ok=True)
    v, fighters, motions = replay_needs(a.replay)
    made = 0
    manifest = []
    for index, (ui, colour, slot, entry) in enumerate(fighters):
        name = fighter_of(ui)
        if not name:
            print('fighter not known: %x' % ui)
            manifest.append('fighter %d' % index)
            continue
        print('fighter', index, name, 'colour', colour, flush=True)
        made += make_fighter(arc, tree, name, colour, a.out)
        made += make_motions(arc, tree, name, motions.get(slot, ()), a.out)
        manifest.append('fighter %d %s_c%02d%s %s%s %s' % (index, name, colour, VM, name, MM, scale_of(arc, tree, name, colour, slot, v, a.out)))
        # the player's other bodies (Nana): the other recorded slots of the same entry (the slot table of the file's header)
        others = [k for k in sorted(motions) if k != slot and v.slot_entry[k] == entry]
        for k, other in zip(others, OTHER_BODIES.get(name, [])):
            print('other body', k, other, flush=True)
            made += make_fighter(arc, tree, other, colour, a.out)
            made += make_motions(arc, tree, other, motions[k], a.out)
            manifest.append('extra %d %d %s_c%02d%s %s%s %s' % (index, k, other, colour, VM, other, MM, scale_of(arc, tree, other, colour, k, v, a.out)))
    # the weapons and items of the file (version 3), the colour of the fighter that made them
    kinds = {}
    for fr in v.frames:
        for o in fr.get('o', ()):
            k = kinds.setdefault((o['cat'], o['kind']), [next((c for u, c, s, e in fighters if e == o['owner']), 0), set()])
            k[1].add(o['motion'])
    for (cat, kind), (colour, ms) in sorted(kinds.items()):
        manifest.append(make_object(arc, tree, cat, kind, colour, ms, a.out))
    stage = next((f for u, f in STAGE_FOLDER.items() if hash40('ui_stage_' + u) == v.ui_stage & M40), None)
    print('stage', stage, 'form', v.stage_form, flush=True)
    if stage:
        made += make_stage(arc, tree, stage, a.out, v.stage_form)
        manifest.append('stage %s' % stage_folder(stage, v.stage_form))
    os.makedirs(os.path.join(a.out, LIST), exist_ok=True)
    with open(os.path.join(a.out, LIST, os.path.basename(a.replay) + '.txt'), 'w') as f:
        f.write('\n'.join(manifest) + '\n')
    print('done', made, flush=True)


if __name__ == '__main__':
    main()
