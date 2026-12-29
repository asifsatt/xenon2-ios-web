// The page: the player's files, the screen, the controls and the speakers
// around the core (web/src/main.cpp).
"use strict";
const App = (() => {
  const $ = (id) => document.getElementById(id);
  const app = { frames: 0, running: false, log: [] };
  let game = null, music = null, core = null;

  // ---- what is kept on this device ------------------------------------------
  const open = () => new Promise((yes, no) => {
    const r = indexedDB.open("xenon2", 1);
    r.onupgradeneeded = () => r.result.createObjectStore("files");
    r.onsuccess = () => yes(r.result);
    r.onerror = () => no(r.error);
  });
  async function store(mode, act) {
    const db = await open();
    try {
      return await new Promise((yes, no) => {
        const t = db.transaction("files", mode), r = act(t.objectStore("files"));
        t.oncomplete = () => yes(r.result);
        t.onerror = t.onabort = () => no(t.error || new Error("not saved"));
      });
    } finally {
      db.close();
    }
  }
  const keep = (key, value) => store("readwrite", (s) => s.put(value, key)).then(() => true, () => false);
  const kept = (key) => store("readonly", (s) => s.get(key)).catch(() => null);
  const setting = (key, value) => {
    try {
      if (value === undefined) return localStorage.getItem("xenon2-" + key);
      localStorage.setItem("xenon2-" + key, value);
      return true;
    } catch { return null; }
  };

  // ---- the CD music: PCM read from the player's files as it plays ----------------
  const Music = {
    turn: 0, at: 0, track: -1, piece: null,
    async play(track) {
      const turn = ++this.turn;
      this.track = track;
      if (!music) return;
      // The add-on's one piece goes on from where it was; a disc's track starts over.
      if (!music.piece) { core._web_music_flush(); this.at = 0; }
      if (track < 0) return;
      try {
        const source = music.piece ? await this.onePiece() : this.discTrack(track);
        while (source && turn === this.turn) {
          const frames = Math.min(16384, source.frames - this.at);
          if (frames <= 0) { if (!this.at) return; this.at = 0; continue; }
          if (!app.running || core._web_music_space() < frames) { await new Promise((r) => setTimeout(r, 100)); continue; }
          const pcm = await source.read(this.at, frames);
          if (turn !== this.turn || !pcm.length) return;
          const p = core._malloc(pcm.length);
          core.HEAPU8.set(pcm, p);
          core._web_music_push(p, pcm.length >> 2);
          core._free(p);
          this.at += frames;
        }
      } catch (e) {
        app.log.push(`music: ${e.message}`);
      }
    },
    discTrack(number) {
      const t = music.tracks.find((t) => t.number === number), file = t && music.files[t.file];
      if (!file) return null;
      const frames = Math.floor((Math.min(t.end, file.size) - t.start) / 4);
      return { frames, read: async (at, n) => new Uint8Array(await file.slice(t.start + at * 4, t.start + (at + n) * 4).arrayBuffer()) };
    },
    async onePiece() {
      const blob = music.piece;
      this.piece ??= Files.parse8svx(new Uint8Array(await blob.slice(0, 65536).arrayBuffer()), blob.size);
      const { frames, left, right } = this.piece;
      const part = async (from, n) => new Uint8Array(await blob.slice(from, from + n).arrayBuffer());
      return { frames, read: async (at, n) => {
        const [l, r] = await Promise.all([part(left + at, n), part(right + at, n)]), out = new Uint8Array(n * 4);
        for (let i = 0; i < n; ++i) { out[4 * i] = out[4 * i + 1] = l[i]; out[4 * i + 2] = out[4 * i + 3] = r[i]; }
        return out;
      } };
    },
  };

  // ---- the speakers: blocks of the mix queued a little ahead -----------------------
  const RATE = 48000, BLOCK = 960, AHEAD = 0.09;
  const Sound = {
    context: null, next: 0, on: setting("sound") !== "off", peak: 0,
    unlock() {                              // iOS lets sound start only from a tap
      try {
        // Heard even with the ring switch on silent (iOS 17 on).
        if (navigator.audioSession) navigator.audioSession.type = "playback";
        this.context ??= new (window.AudioContext || window.webkitAudioContext)({ sampleRate: RATE });
        if (this.context.state !== "running") this.context.resume().catch(() => {});
      } catch (e) { app.log.push(`sound: ${e.message}`); }
    },
    fill() {
      const c = this.context;
      if (!c || c.state !== "running") return;
      if (this.next < c.currentTime) this.next = Math.ceil((c.currentTime + 0.02) * RATE) / RATE;
      while (this.next < c.currentTime + AHEAD) {
        const at = core._web_mix(BLOCK) >> 1, pcm = core.HEAP16.subarray(at, at + BLOCK * 2);
        const b = c.createBuffer(2, BLOCK, RATE), l = b.getChannelData(0), r = b.getChannelData(1);
        for (let i = 0; i < BLOCK; ++i) {
          l[i] = pcm[2 * i] / 32768;
          r[i] = pcm[2 * i + 1] / 32768;
          if (l[i] > this.peak) this.peak = l[i];
        }
        if (this.on) {
          const s = c.createBufferSource();
          s.buffer = b;
          s.connect(c.destination);
          s.start(this.next);
        }
        this.next += BLOCK / RATE;
      }
    },
  };

  // ---- the controls -------------------------------------------------------------
  const UP = 1, DOWN = 2, LEFT = 4, RIGHT = 8, FIRE = 16, FIRE2 = 32;
  const held = { stick: 0, a: 0, keys: 0 };
  let flick = 0;
  let auto = setting("auto") === "on", endless = setting("lives") !== "off", ship = +(setting("ship") ?? 1), shield = setting("shield") !== "off", rich = setting("money") !== "off", level = +setting("level") || 1, launching = false;
  const KEYS = { ArrowUp: UP, ArrowDown: DOWN, ArrowLeft: LEFT, ArrowRight: RIGHT, KeyZ: FIRE, Space: FIRE, KeyX: FIRE2 };
  // Eight ways from a direction, or none inside the dead zone.
  function ways(x, y, dead) {
    if (Math.hypot(x, y) < dead) return 0;
    const slice = Math.round(Math.atan2(y, x) / (Math.PI / 4)) & 7;
    return [RIGHT, RIGHT | DOWN, DOWN, DOWN | LEFT, LEFT, LEFT | UP, UP, UP | RIGHT][slice];
  }
  function gamepad() {
    let bits = 0;
    for (const p of navigator.getGamepads?.() ?? []) {
      if (!p) continue;
      const b = (i) => p.buttons[i]?.pressed;
      bits |= ways(p.axes[0] || 0, p.axes[1] || 0, 0.4) | (b(12) && UP) | (b(13) && DOWN) | (b(14) && LEFT) | (b(15) && RIGHT);
      if (b(0) || b(7)) bits |= FIRE;
      if (b(1) || b(2)) bits |= FIRE2;
    }
    return bits;
  }
  function joystick() {
    let bits = held.stick | held.a | held.keys | gamepad();
    // A touch that came and went since the last frame still counts for one.
    if (!held.stick) bits |= flick & 15;
    bits |= flick & FIRE;
    flick = 0;
    // From Start into the game: fire through the credits and the menu (one
    // player), until the level begins or the player takes over.
    if (bits || (launching !== true && app.frames > launching)) launching = false;
    if (launching) return app.frames % 50 < 8 ? FIRE : 0;
    if (bits & (UP | DOWN)) if ((bits & (UP | DOWN)) === (UP | DOWN)) bits &= ~(UP | DOWN);
    if ((bits & (LEFT | RIGHT)) === (LEFT | RIGHT)) bits &= ~(LEFT | RIGHT);
    if (auto && bits & FIRE && app.frames % 12 >= 6) bits &= ~FIRE;
    return bits;
  }
  // iOS doesn't always say that a finger has gone (a swipe from the edge, a
  // notification, the page put away), which would leave a direction held. So
  // each control can be let go, and every touch checks it against the fingers
  // that are really on the screen.
  const controls = [];                      // [its zone, how many fingers it thinks it has, let go down to n]
  const letGo = () => { for (const c of controls) c.keep(0); held.keys = flick = 0; };
  function watchTouches() {
    const check = (e) => {
      for (const c of controls) {
        const n = [...e.touches].filter((t) => c.zone.contains(t.target)).length;
        if (c.count() > n) c.keep(n);
      }
    };
    for (const type of ["touchstart", "touchend", "touchcancel"]) document.addEventListener(type, check, { capture: true, passive: true });
    // Ours alone: no swipe back, zoom or magnifier from the controls.
    for (const c of controls) for (const type of ["touchstart", "touchmove"])
      c.zone.addEventListener(type, (e) => { if (e.cancelable && !$("pause").contains(e.target)) e.preventDefault(); }, { passive: false });
    for (const type of ["blur", "pagehide", "orientationchange"]) addEventListener(type, letGo);
  }
  function stick() {
    // The left half of the screen, picture included. Nothing shows: the ship
    // steers from wherever the finger lands.
    const zone = $("stick"), REACH = 16, DEAD = 5;      // CSS pixels: small, so a turn takes a flick
    let finger = null, cx = 0, cy = 0;
    $("steer").hidden = setting("steered") === "yes";
    const move = (e) => {
      const x = e.clientX, y = e.clientY;
      const d = Math.hypot(x - cx, y - cy);
      // Pushed past its reach, the stick comes along, so turning back is quick.
      if (d > REACH) { cx = x - (x - cx) * REACH / d; cy = y - (y - cy) * REACH / d; }
      held.stick = ways(x - cx, y - cy, DEAD);
      flick |= held.stick;
      if (held.stick && !$("steer").hidden) { $("steer").hidden = true; setting("steered", "yes"); }
    };
    const begin = (e) => {                   // the newest finger has the stick
      finger = e.pointerId;
      cx = e.clientX;
      cy = e.clientY;
      try { zone.setPointerCapture(finger); } catch {}
      move(e);
    };
    zone.addEventListener("pointerdown", begin);
    zone.addEventListener("pointermove", (e) => {
      if (e.pointerId === finger) move(e);
      else if (finger === null && e.buttons) begin(e);      // let go for it, but still there
    });
    const drop = () => {
      finger = null;
      held.stick = 0;
    };
    for (const end of ["pointerup", "pointercancel", "lostpointercapture"]) zone.addEventListener(end, (e) => { if (e.pointerId === finger) drop(); });
    controls.push({ zone, count: () => (finger === null ? 0 : 1), keep: (n) => { if (!n) drop(); } });
  }
  function pads() {
    // A finger anywhere on the right side fires.
    const zone = $("fire"), list = [[$("a"), "a", FIRE]], fingers = new Map();
    const show = () => list.forEach(([e, key, bit]) => {
      const on = [...fingers.values()].includes(key);
      held[key] = on ? bit : 0;
      flick |= held[key];
      e.classList.toggle("on", on);
    });
    const nearest = (e) => list.map(([p, key]) => {
      const b = p.getBoundingClientRect();
      return [Math.hypot(e.clientX - b.left - b.width / 2, e.clientY - b.top - b.height / 2) - b.width / 2, key];
    }).sort((x, y) => x[0] - y[0])[0][1];
    const set = (e) => { fingers.set(e.pointerId, nearest(e)); show(); };
    zone.addEventListener("pointerdown", (e) => {
      if (e.target === $("pause")) return;
      try { zone.setPointerCapture(e.pointerId); } catch {}
      set(e);
    });
    zone.addEventListener("pointermove", (e) => { if (fingers.has(e.pointerId)) set(e); });
    for (const end of ["pointerup", "pointercancel", "lostpointercapture"]) zone.addEventListener(end, (e) => { fingers.delete(e.pointerId); show(); });
    controls.push({ zone, count: () => fingers.size, keep: (n) => {
      for (const id of [...fingers.keys()].slice(0, fingers.size - n)) fingers.delete(id);       // the oldest
      show();
    } });
  }

  // ---- the screen ------------------------------------------------------------------
  // On the graphics chip where there is one, else the core does the smoothing.
  let canvas = $("screen"), fresh = true;
  const gpu = setting("gpu") === "off" ? null : Screen.create(canvas, setting("gpu") === "force", () => { fresh = true; if (core) draw(); });
  if (!gpu && setting("gpu") !== "off") {           // a canvas tried for one kind of drawing may not do the other
    const plain = canvas.cloneNode();
    canvas.replaceWith(plain);
    canvas = plain;
  }
  const paint = gpu ? null : canvas.getContext("2d", { alpha: false });
  let rows = 0, scale = 0;
  // HD: the picture at 4 times its size with its edges smoothed; 2 without a
  // graphics chip, or as it is if even that takes too long.
  const MOST = gpu ? 4 : 2;
  // Enhanced: HD with richer colours, soft shading and glow; the graphics chip's only.
  const LOOKS = gpu ? ["enhanced", "hd", "original"] : ["hd", "original"];
  let look = LOOKS.includes(setting("graphics")) ? setting("graphics") : LOOKS[0], most = MOST, spent = 0, drawn = 0, lighter = false;
  function draw() {
    // The rows the game's display uses (at least 200), so the picture fills the
    // screen; the 256 of a PAL screen are 4:3.
    const top = core._web_top(), bottom = core._web_bottom();
    const want = Math.min(256, Math.max(200, bottom - top)), from = Math.max(0, Math.min(256 - want, Math.round((top + bottom - want) / 2)));
    const k = look !== "original" ? most : 1;
    if (want !== rows || k !== scale) {
      rows = want;
      scale = k;
      canvas.width = 320 * k;
      canvas.height = want * k;
      fresh = true;
      canvas.style.imageRendering = k > 1 ? "auto" : "pixelated";
      canvas.style.aspectRatio = `${4 * 256} / ${3 * want}`;
    }
    const began = performance.now();
    let at = core._web_screen() + from * 320 * 4;
    // The game draws a new picture every third frame or so.
    if (!core._web_changed(at, want) && !fresh) return;
    fresh = false;
    if (gpu) return gpu.draw(core.HEAPU8.subarray(at, at + 320 * want * 4), want, k, look === "enhanced" && !lighter);
    if (k > 1) at = core._web_upscale(at, want, k);
    paint.putImageData(new ImageData(new Uint8ClampedArray(core.HEAPU8.buffer, at, 320 * want * k * k * 4), 320 * k, want * k), 0, 0);
    spent += performance.now() - began;
    if (++drawn === 100) {
      app.drawing = spent / drawn;
      if (k > 1 && app.drawing > 7) most = k / 2;
      spent = drawn = 0;
    }
  }
  const size = () => {
    const css = getComputedStyle($("game"));
    document.documentElement.style.setProperty("--h", `${innerHeight - parseFloat(css.paddingTop) - parseFloat(css.paddingBottom)}px`);
  };

  // ---- running -----------------------------------------------------------------------
  let hz = 50, FRAME = 1000 / hz;           // PAL; an NTSC version was made for 60
  function rate(value) {
    hz = value;
    FRAME = 1000 / hz;
    core?._web_rate(hz);
    $("speed").textContent = `Speed: ${hz} Hz`;
  }
  // Enhanced slowing the game down gives way to HD, if that turns out to help
  // (it won't where the browser itself is held to 30 frames, as in Low Power Mode).
  const pace = { ticks: 0, from: 0, trial: 0, done: false };
  function watchPace(now) {
    if (pace.done || look !== "enhanced") return;
    if (!pace.ticks++) { pace.from = now; return; }
    if (pace.ticks <= 90) return;
    const each = (now - pace.from) / (pace.ticks - 1);
    pace.ticks = 0;
    if (pace.trial) {
      pace.done = true;
      if (each > pace.trial * 0.8) lighter = false;
    } else if (each > 24) {
      pace.trial = each;
      lighter = true;
    }
    labels();
  }
  let last = 0, owed = 0, next = 0;
  function tick(now) {
    if (!app.running) return;
    next = requestAnimationFrame(tick);
    owed = Math.min(owed + now - last, FRAME * 5);     // behind: don't try to catch it all up
    last = now;
    watchPace(now);
    try {
      let ran = false;
      while (owed >= FRAME) {
        owed -= FRAME;
        core._web_joystick(joystick());
        core._web_frame();
        ++app.frames;
        ran = true;
      }
      if (ran) draw();
      Sound.fill();
    } catch (e) {
      crash(e);
    }
  }
  function run() {
    if (app.running || !core) return;
    $("menu").hidden = true;
    app.running = true;
    pace.ticks = 0;
    last = performance.now();
    owed = 0;
    cancelAnimationFrame(next);             // one from before a pause may still be due
    next = requestAnimationFrame(tick);
  }
  function menu(title, text) {
    app.running = false;
    letGo();
    $("menuTitle").textContent = title;
    $("menuText").hidden = !text;
    $("menuText").textContent = text || "";
    $("resume").hidden = !!text;
    $("copy").hidden = !text;
    $("copy").textContent = "Copy report";
    $("menu").hidden = false;
  }
  function crash(e) {
    core = null;
    ++Music.turn;
    menu("The game stopped", `${e?.message || e}\nframe ${app.frames}; ${navigator.userAgent}\n\n${app.log.slice(-60).join("").slice(-3000)}`);
  }

  async function start() {
    ++Music.turn;
    core = null;
    app.running = false;
    app.frames = 0;
    launching = false;
    app.log.length = 0;
    const host = {
      log: (line) => { app.log.push(line); if (app.log.length > 2000) app.log.splice(0, 1000); },
      readFile: (name) => game.get(name.toLowerCase()) || null,
      disk: (n) => {
        if (n === 2 && launching === true) launching = app.frames + 400;     // a level is on it; "Get ready" waits for fire too
        return game.get(`disk.${n}`) || null;
      },
      readSave: (name) => {
        const v = setting(name);
        return v ? Uint8Array.from(atob(v), (c) => c.charCodeAt(0)) : null;
      },
      writeSave: (name, bytes) => setting(name, btoa(String.fromCharCode(...bytes))) === true,
      music: (track) => { Music.play(track); },
    };
    $("play").textContent = "Starting…";
    try {
      core = await createCore({ host }).catch((e) => {
        app.log.push(`no WebAssembly (${e.message}): using JavaScript\n`);
        return createCoreJs({ host });
      });
      if (game.has("slave")) {
        core.HEAPU8.set(Files.relocate(game.get("slave"), 0).subarray(0, 0x10000), core._web_slave());
        rate(+setting("hz") || (game.get("ntsc") ? 60 : 50));
        core._web_start_slave(0, 1);           // the introduction skipped
        launching = true;
      } else {
        rate(50);
        core.HEAPU8.set(Files.relocate(game.get("x2")), core._web_memory());
        core._web_start();
      }
      core._web_endless_lives(endless ? 1 : 0);
      core._web_ship_speed(ship);
      core._web_no_damage(shield ? 1 : 0);
      core._web_money(rich ? 1 : 0);
      core._web_first_level(level);
      $("changeLevel").hidden = !game.has("slave");
      $("speed").hidden = !game.has("slave");      // the CDTV version is PAL
      $("setup").hidden = true;
      $("game").hidden = false;
      size();
      scrollTo(0, 0);
      run();
    } catch (e) {
      crash(e);
    }
    show();
  }

  // ---- choosing files --------------------------------------------------------------------
  const problem = (text) => { $("problem").hidden = !text; $("problem").textContent = text || ""; };
  function show() {
    $("gameState").textContent = !game ? "" : game.has("slave") ? "Ready: the floppy version" : `Ready: the CDTV version, ${game.size} files`;
    $("hint").hidden = !!game;
    if (music) $("musicState").textContent = music.piece ? "Ready: the add-on’s piece" : `Ready: ${music.tracks.length} disc tracks`;
    $("play").textContent = !game ? "Choose game file" : game.has("slave") && level > 1 ? `Start level ${level}` : "Start";
    $("pickLevel").hidden = !game?.has("slave");
  }
  async function pick(input, state) {
    const files = [...input.files];
    input.value = "";
    if (!files.length) return;
    problem();
    const before = $(state).textContent;
    $(state).textContent = "Reading…";
    await new Promise((r) => setTimeout(r, 30));       // let that be seen
    try {
      const got = await Files.sort(files);
      $(state).textContent = before;
      if (got.game) {
        game = got.game;
        if (!(await keep("game", game))) problem("The game is ready to play, but this browser won’t keep it: you’ll pick it again next time.");
      }
      if (got.music) {
        music = got.music;
        Music.piece = null;
        Music.at = 0;
        if (!(await keep("music", music))) problem("The music is ready to play, but it’s too big for this browser to keep: you’ll pick it again next time.");
      }
      navigator.storage?.persist?.().catch(() => {});
    } catch (e) {
      $(state).textContent = before;
      problem(e.message);
    }
    show();
  }

  // ---- wiring ---------------------------------------------------------------------------
  $("gameFile").onchange = (e) => pick(e.target, "gameState");
  $("musicFile").onchange = (e) => pick(e.target, "musicState");
  $("play").onclick = () => {
    if (!game) return $("gameFile").click();
    problem();
    Sound.unlock();
    start();
  };
  $("change").onclick = () => $("gameFile").click();
  $("copy").onclick = async () => {
    try { await navigator.clipboard.writeText($("menuText").textContent); $("copy").textContent = "Copied"; }
    catch { getSelection().selectAllChildren($("menuText")); }
  };
  $("pause").onclick = () => menu("Paused");
  $("resume").onclick = () => { Sound.unlock(); run(); };
  $("restart").onclick = () => { Sound.unlock(); start(); };
  $("quit").onclick = () => {
    app.running = false;
    core = null;
    ++Music.turn;
    $("menu").hidden = $("game").hidden = true;
    $("setup").hidden = false;
  };
  const labels = () => {
    $("sound").textContent = `Sound: ${Sound.on ? "on" : "off"}`;
    $("lives").textContent = `Infinite lives: ${endless ? "on" : "off"}`;
    $("shield").textContent = `Invincible: ${shield ? "on" : "off"}`;
    $("money").textContent = `Money: ${rich ? "unlimited" : "normal"}`;
    $("ship").textContent = `Ship: ${["normal", "fast", "fastest"][ship]}`;
    $("graphics").textContent = `Graphics: ${{ enhanced: lighter ? "HD (Enhanced too slow)" : "Enhanced", hd: "HD", original: "original" }[look]}`;
    $("auto").textContent = `Auto-fire: ${auto ? "on" : "off"}`;
  };
  $("sound").onclick = () => { Sound.on = !Sound.on; setting("sound", Sound.on ? "on" : "off"); labels(); };
  $("lives").onclick = () => { endless = !endless; core?._web_endless_lives(endless ? 1 : 0); setting("lives", endless ? "on" : "off"); labels(); };
  $("shield").onclick = () => { shield = !shield; core?._web_no_damage(shield ? 1 : 0); setting("shield", shield ? "on" : "off"); labels(); };
  $("money").onclick = () => { rich = !rich; core?._web_money(rich ? 1 : 0); setting("money", rich ? "on" : "off"); labels(); };
  // A level chosen starts at once, here and on later visits.
  const levels = () => {
    for (const b of document.querySelectorAll("[data-level]")) b.setAttribute("aria-current", +b.dataset.level === level);
    $("levels").hidden = false;
  };
  $("pickLevel").onclick = $("changeLevel").onclick = levels;
  $("noLevel").onclick = () => { $("levels").hidden = true; };
  for (const b of document.querySelectorAll("[data-level]")) b.onclick = () => {
    level = +b.dataset.level;
    setting("level", level);
    $("levels").hidden = true;
    Sound.unlock();
    start();
  };
  $("ship").onclick = () => { ship = (ship + 1) % 3; core?._web_ship_speed(ship); setting("ship", ship); labels(); };
  $("graphics").onclick = () => { look = LOOKS[(LOOKS.indexOf(look) + 1) % LOOKS.length]; most = MOST; spent = drawn = 0; lighter = false; pace.trial = 0; pace.done = false; setting("graphics", look); labels(); fresh = true; if (core) draw(); };
  $("auto").onclick = () => { auto = !auto; setting("auto", auto ? "on" : "off"); labels(); };
  $("speed").onclick = () => { rate(hz === 50 ? 60 : 50); setting("hz", hz); };
  labels();
  stick();
  pads();
  watchTouches();
  addEventListener("keydown", (e) => {
    if (!app.running) return;
    if (e.code === "Escape") return menu("Paused");
    if (!KEYS[e.code]) return;
    e.preventDefault();
    held.keys |= KEYS[e.code];
    $("game").classList.add("keys");          // a keyboard: the picture takes the whole screen
  });
  addEventListener("keyup", (e) => { held.keys &= ~(KEYS[e.code] || 0); });
  addEventListener("pointerdown", (e) => {
    if (e.pointerType === "touch") $("game").classList.remove("keys");
    if (app.running) Sound.unlock();          // after a call or Siri took the speakers
  });
  addEventListener("resize", size);
  document.addEventListener("visibilitychange", () => { if (document.hidden && app.running) menu("Paused"); });
  document.addEventListener("gesturestart", (e) => e.preventDefault());
  $("game").addEventListener("touchmove", (e) => e.preventDefault(), { passive: false });

  if (document.querySelector("link[rel=manifest]")) navigator.serviceWorker?.register("sw.js").catch(() => {});
  (async () => {
    game = (await kept("game")) || game;
    music = (await kept("music")) || music;
    show();
  })();
  return Object.assign(app, { Sound, Music, held, joystick, gpu, redraw: () => { fresh = true; draw(); }, canvas, engine: () => core });
})();
