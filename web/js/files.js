// The player's files, as src and tools/ handle them on a PC: LhA archives
// unpacked, X2 relocated into memory (tools/extract.py), and the CD music
// from a BIN/CUE rip or the Xenon2Audio add-on (tools/music.py).
"use strict";
const Files = (() => {
  const be32 = (d, at) => ((d[at] << 24) | (d[at + 1] << 16) | (d[at + 2] << 8) | d[at + 3]) >>> 0;
  const le32 = (d, at) => ((d[at + 3] << 24) | (d[at + 2] << 16) | (d[at + 1] << 8) | d[at]) >>> 0;
  const le16 = (d, at) => d[at] | (d[at + 1] << 8);
  const text = (d, from, to) => String.fromCharCode(...d.subarray(from, to));

  // ---- LhA ----------------------------------------------------------------
  const CRC = new Uint16Array(256).map((_, i) => {
    for (let k = 0; k < 8; ++k) i = i & 1 ? (i >> 1) ^ 0xa001 : i >> 1;
    return i;
  });
  function crc16(d) {
    let c = 0;
    for (let i = 0; i < d.length; ++i) c = CRC[(c ^ d[i]) & 255] ^ (c >> 8);
    return c;
  }

  // A canonical Huffman table: `bits` index bits, longer codes in a tree.
  function huffman(lengths, count, bits) {
    const table = new Int32Array(1 << bits).fill(-1), tree = [];
    let code = 0;
    for (let len = 1; len <= 16; ++len) {
      for (let s = 0; s < count; ++s) {
        if (lengths[s] !== len) continue;
        if (code >= 1 << len) throw new Error("The archive is damaged (bad code table).");
        if (len <= bits) {
          table.fill((s << 5) | len, code << (bits - len), (code + 1) << (bits - len));
        } else {
          let at = code >> (len - bits), node = table[at];
          if (node === -1) { node = tree.push([-1, -1]) - 1; table[at] = -2 - node; } else node = -2 - node;
          for (let b = len - bits - 1; b > 0; --b) {
            const way = (code >> b) & 1;
            if (tree[node][way] === -1) tree[node][way] = -2 - (tree.push([-1, -1]) - 1);
            node = -2 - tree[node][way];
          }
          tree[node][code & 1] = (s << 5) | len;
        }
        ++code;
      }
      code <<= 1;
    }
    return { table, tree, bits, only: -1 };
  }

  // -lh4- to -lh7-: LZ77 with static Huffman blocks.
  function unlh(d, size, dictBits) {
    const out = new Uint8Array(size), pbit = dictBits > 14 ? 5 : 4, np = dictBits + 1;
    let at = 0, buffer = 0, have = 0, n = 0, block = 0, codes, offsets;
    const need = (k) => { while (have < k) { buffer = (buffer << 8) | (at < d.length ? d[at] : 0); ++at; have += 8; } };
    const bitsOf = (k) => {
      if (!k) return 0;
      need(k);
      have -= k;
      const v = (buffer >>> have) & ((1 << k) - 1);
      buffer &= (1 << have) - 1;
      return v;
    };
    const symbol = (h) => {
      if (h.only >= 0) return h.only;
      need(16);
      let e = h.table[(buffer >>> (have - h.bits)) & ((1 << h.bits) - 1)];
      for (let b = have - h.bits - 1; e < -1; --b) e = h.tree[-2 - e][(buffer >>> b) & 1];
      if (e === -1) throw new Error("The archive is damaged (bad code).");
      have -= e & 31;
      buffer &= (1 << have) - 1;
      return e >> 5;
    };
    const lengthsTable = (count, countBits, special) => {
      const used = bitsOf(countBits), lengths = new Uint8Array(Math.max(count, 32));
      if (!used) return { only: bitsOf(countBits) };
      for (let i = 0; i < used; ) {
        let len = bitsOf(3);
        if (len === 7) while (bitsOf(1)) if (++len > 16) throw new Error("The archive is damaged (bad length).");
        lengths[i++] = len;
        if (i === special) i += bitsOf(2);
      }
      return huffman(lengths, count, 8);
    };
    while (n < size) {
      if (!block) {
        block = bitsOf(16);
        if (!block || at > d.length + 8) throw new Error("The archive is damaged (cut short).");
        const t = lengthsTable(19, 5, 3), used = bitsOf(9);
        if (!used) {
          codes = { only: bitsOf(9) };
        } else {
          const lengths = new Uint8Array(1024);
          for (let i = 0; i < used; ) {
            const s = symbol(t);
            if (s > 2) lengths[i++] = s - 2;
            else i += s === 0 ? 1 : s === 1 ? bitsOf(4) + 3 : bitsOf(9) + 20;
          }
          codes = huffman(lengths, 510, 12);
        }
        offsets = lengthsTable(np, pbit, -1);
      }
      --block;
      const c = symbol(codes);
      if (c < 256) { out[n++] = c; continue; }
      const p = symbol(offsets), back = (p > 1 ? (1 << (p - 1)) | bitsOf(p - 1) : p) + 1;
      for (let k = c - 253; k > 0 && n < size; --k, ++n) out[n] = n >= back ? out[n - back] : 32;
    }
    return out;
  }
  const DICT = { "-lh4-": 12, "-lh5-": 13, "-lh6-": 15, "-lh7-": 16 };

  // Each file of an archive as {path, read()}.
  function lha(d) {
    const files = [];
    for (let at = 0; at + 21 < d.length && d[at]; ) {
      const method = text(d, at + 2, at + 7), level = d[at + 20], original = le32(d, at + 11);
      if (!/^-l[hz][0-9ds]-$/.test(method)) throw new Error("This isn't a readable LhA archive.");
      let packed = le32(d, at + 7), name = "", folder = "", crc, data, next;
      if (level < 2) {
        const end = at + 22 + d[at + 21], header = at + d[at] + 2;
        name = text(d, at + 22, end);
        crc = le16(d, end);
        data = header;
        next = header;
      } else if (level === 2) {
        crc = le16(d, at + 21);
        next = at + 24;
        data = at + le16(d, at);
      } else {
        throw new Error("This LhA archive is of a kind this page can't open.");
      }
      if (level) {                          // extended headers
        const chain = level === 1 ? next - 2 : at + 24;
        for (let size = le16(d, chain), p = chain + 2; size > 2 && p + size <= d.length; ) {
          const value = [p + 1, p + size - 2];
          if (d[p] === 1) name = text(d, ...value);
          else if (d[p] === 2) folder = text(d, ...value);
          if (level === 1) { packed -= size; data += size; }
          p += size;
          size = le16(d, p - 2);
        }
      }
      if (data + packed > d.length) throw new Error("The archive is cut short: copy it to the phone again.");
      const start = data, bytes = packed;
      // Amiga archives may keep the file's comment after its name.
      const path = (folder + (folder && !/[\xff\/\\]$/.test(folder) ? "/" : "") + name).split("\0")[0].replace(/[\\\xff]/g, "/");
      if (method !== "-lhd-" && path && !path.endsWith("/")) files.push({
        path, size: original,
        read() {
          const body = d.subarray(start, start + bytes);
          if (method !== "-lh0-" && method !== "-lz4-" && !DICT[method]) throw new Error(`${path}: packed as ${method}, which this page can't open.`);
          const out = DICT[method] ? unlh(body, original, DICT[method]) : body.slice();
          if (crc16(out) !== crc) throw new Error(`${path} is damaged in the archive.`);
          return out;
        },
      });
      at = data + packed;
    }
    return files;
  }

  // ---- X2, relocated at $400 as WHDLoad's resload_Relocate does ------------------
  const LOAD = 0x400, MEMORY = 0x100000;
  // The program at `load`, in a 1 MB memory: X2, or a floppy version's slave.
  function relocate(exe, load = LOAD) {
    let at = 0;
    const next = () => { if (at + 4 > exe.length) throw new Error("The game's program file is cut short."); at += 4; return be32(exe, at - 4); };
    if (next() !== 0x3f3) throw new Error("The game's program file is damaged.");
    for (let n; (n = next()); ) at += 4 * n;
    next();
    const first = next(), last = next(), hunks = [];
    let base = load;
    for (let i = first; i <= last; ++i) {
      hunks.push(base);
      base = (base + (next() & 0x3fffffff) * 4 + 7) & ~7;
      if (base > MEMORY) throw new Error("The game's program does not fit in memory.");
    }
    const memory = new Uint8Array(MEMORY);
    for (let index = 0; at < exe.length && index < hunks.length; ) {
      const kind = next() & 0x3fffffff, hunk = hunks[index];
      if (kind === 0x3e9 || kind === 0x3ea) {
        const bytes = next() * 4;
        memory.set(exe.subarray(at, at + bytes), hunk);
        at += bytes;
      } else if (kind === 0x3eb) {
        next();
      } else if (kind === 0x3ec) {
        for (let n; (n = next()); ) {
          const target = hunks[next()];
          while (n--) {
            const where = hunk + next(), v = be32(memory, where) + target;
            memory.set([v >>> 24, v >>> 16, v >>> 8, v], where);
          }
        }
      } else if (kind === 0x3f0) {
        for (let n; (n = next()); ) at += 4 * n + 4;
      } else if (kind === 0x3f1) {
        at += 4 * next();
      } else if (kind === 0x3f2) {
        ++index;
      } else {
        throw new Error("The game's program has a part this page doesn't know.");
      }
    }
    return memory;
  }

  // ---- music: each a {tracks} or {piece} of PCM read as it is needed ---------------
  // A cue sheet's audio tracks: {number, file, start, end} in bytes, from
  // INDEX 01 up to where the next track of the same file begins.
  function parseCue(sheet) {
    const tracks = [];
    let file = null;
    for (const line of sheet.split(/\r?\n/)) {
      const w = line.trim().split(/\s+/);
      if (/^file$/i.test(w[0])) {
        const m = /file\s+(?:"(.*)"|(\S+))/i.exec(line);
        file = (m[1] ?? m[2]).split(/[\\/]/).pop();
      } else if (/^track$/i.test(w[0])) {
        const size = /\/(\d+)/.exec(w[2]);
        tracks.push({ number: +w[1], audio: /^audio$/i.test(w[2]), file, sector: size ? +size[1] : 2352, index: {} });
      } else if (/^index$/i.test(w[0]) && tracks.length) {
        const [m, s, f] = w[2].split(":").map(Number);
        tracks[tracks.length - 1].index[+w[1]] = (m * 60 + s) * 75 + f;
      }
    }
    let previous = null;
    for (const t of tracks) {
      const first = t.index[0] ?? t.index[1] ?? 0, same = previous && previous.file === t.file;
      const begin = same ? previous.begin + (first - previous.first) * previous.sector : first * t.sector;
      if (same) previous.end = begin;
      Object.assign(t, { first, begin, start: begin + ((t.index[1] ?? first) - first) * t.sector, end: Infinity });
      previous = t;
    }
    return tracks.filter((t) => t.audio).map(({ number, file, start, end }) => ({ number, file, start, end }));
  }

  // An uncompressed 8SVX at 44.1 kHz: where its left and right samples lie.
  // d is the file's start (its headers), total the size of all of it.
  function parse8svx(d, total) {
    if (text(d, 0, 4) !== "FORM" || text(d, 8, 12) !== "8SVX") throw new Error("The music file is not an 8SVX sound.");
    let rate = 0, channels = 2, body = null;
    for (let at = 12; at + 8 <= d.length; ) {
      const id = text(d, at, at + 4), size = be32(d, at + 4);
      if (id === "VHDR") {
        rate = (d[at + 20] << 8) | d[at + 21];
        if (d[at + 23]) throw new Error("The music file is compressed, which this page can't play.");
      } else if (id === "CHAN") channels = be32(d, at + 8) === 6 ? 2 : 1;
      else if (id === "BODY") body = [at + 8, Math.min(size, total - at - 8)];
      at += 8 + size + (size & 1);
    }
    if (rate !== 44100 || !body) throw new Error("The music file is not at 44.1 kHz.");
    const frames = Math.floor(body[1] / channels);
    return { frames, left: body[0], right: body[0] + (channels === 2 ? frames : 0) };
  }

  // ---- what the player picked ----------------------------------------------------
  const base = (path) => path.split("/").pop();
  const GAME = /^(x|x2|intro|piccode|level[1-5]|picdata[1-9bc]|sounds\d\d|speech\d\d)$/i;
  const NEEDED = ["x2", "intro", "piccode", "level1", "level2", "level3", "level4", "level5"];

  // A floppy version's WHDLoad install: its slave and disk images, from
  // [name, read] pairs of one folder.
  function floppy(entries) {
    const slave = entries.find(([n]) => /\.slave$/i.test(n)), game = new Map();
    if (!slave) return null;
    for (const [n, read] of entries) if (/^disk\.\d$/i.test(n)) game.set(n.toLowerCase(), read);
    if (!game.has("disk.1") || !game.has("disk.2")) return null;
    game.set("slave", slave[1]);
    game.set("ntsc", () => (/ntsc/i.test(slave[0]) ? new Uint8Array(1) : null));
    return game;
  }

  // From picked File objects: {game: Map of lower-case name to bytes, or null;
  // music: what to keep for the music, or null}.
  async function sort(picked) {
    const bytes = async (f) => new Uint8Array(await f.arrayBuffer());
    const game = new Map();
    let music = null;
    const loose = [];
    for (const f of picked) {
      if (!/\.(lha|lzh)$/i.test(f.name)) { loose.push(f); continue; }
      const inside = lha(await bytes(f));
      const x2 = inside.find((e) => /(^|\/)x2$/i.test(e.path));
      if (x2) {
        const folder = x2.path.slice(0, -2);
        for (const e of inside) if (e.path.startsWith(folder) && !e.path.slice(folder.length).includes("/"))
          game.set(base(e.path).toLowerCase(), e.read());
      }
      const btb = inside.find((e) => /(^|\/)btb\.8svx$/i.test(e.path));
      if (!x2) {
        const slave = inside.find((e) => /\.slave$/i.test(e.path)), folder = slave && slave.path.slice(0, -base(slave.path).length);
        const disks = slave && floppy(inside.filter((e) => e.path === folder + base(e.path)).map((e) => [base(e.path), () => e.read()]));
        if (disks) for (const [n, read] of disks) game.set(n, read());
      }
      if (btb) music = { piece: new Blob([btb.read()]) };
      if (!x2 && !btb && !game.has("slave")) throw new Error(`${f.name} isn’t a WHDLoad install of Xenon 2, or its music add-on.`);
    }
    for (const f of loose) if (GAME.test(f.name)) game.set(f.name.toLowerCase(), await bytes(f));
    const disks = floppy(loose.map((f) => [f.name, () => bytes(f)]));
    if (disks) for (const [n, read] of disks) game.set(n, await read());
    const svx = loose.find((f) => /\.8svx$/i.test(f.name)), cue = loose.find((f) => /\.cue$/i.test(f.name));
    if (svx) music = { piece: svx };
    if (cue) {
      const find = (name) => loose.find((f) => f.name.toLowerCase() === name.toLowerCase());
      const tracks = parseCue(await cue.text()), files = {}, missing = new Set();
      for (const t of tracks) {
        const f = find(t.file);
        if (f) files[t.file] = f;
        else missing.add(t.file);
      }
      if (missing.size) throw new Error(`Pick the disc's .bin files together with the .cue. Missing: ${[...missing].slice(0, 3).join(", ")}${missing.size > 3 ? "…" : ""}`);
      if (!tracks.length) throw new Error("The .cue has no music tracks in it.");
      music = { tracks, files };
    }
    if (game.has("slave")) {
      relocate(game.get("slave"));           // checks it
    } else if (game.size) {
      const missing = NEEDED.filter((n) => !game.has(n));
      if (missing.length) throw new Error(`Some of the game is missing: ${missing.join(", ")}. Pick the .lha itself, or every file in its data folder.`);
      relocate(game.get("x2"));              // checks it
    }
    if (!game.size && !music) throw new Error("None of those are the game's files. Pick the WHDLoad install of Xenon 2 (.lha).");
    return { game: game.size ? game : null, music };
  }

  return { lha, relocate, parseCue, parse8svx, sort };
})();
if (typeof module !== "undefined") module.exports = Files;
