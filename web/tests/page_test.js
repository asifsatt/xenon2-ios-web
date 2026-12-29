// The page in Chromium as an iPhone, on the stand-in game (demo.py):
//   node web/tests/page_test.js <demo folder> <folder for screenshots>
const { chromium, devices } = require("playwright");
const fs = require("fs"), path = require("path");
const [demo, shots] = process.argv.slice(2);
let bad = 0;
const check = (what, ok, more = "") => { if (!ok) ++bad; console.log(`${ok ? "ok  " : "FAIL"} ${what} ${more}`); };

(async () => {
  const browser = await chromium.launch({ args: ["--autoplay-policy=user-gesture-required"] });
  const context = await browser.newContext({ ...devices["iPhone 13"] });
  const page = await context.newPage(), errors = [];
  page.on("pageerror", (e) => errors.push(e.message));
  await page.route("**/*", (r) => r.request().url().startsWith("http://page/")
    ? r.fulfill({ contentType: "text/html", body: fs.readFileSync(path.join(__dirname, "../dist/index.html")) }) : r.abort());
  // First without the graphics chip (its picture can be read back), at the end with it.
  await page.addInitScript(() => { if (localStorage.getItem("xenon2-gpu") === null) localStorage.setItem("xenon2-gpu", "off"); });
  await page.goto("http://page/");
  await page.screenshot({ path: path.join(shots, "setup.png") });
  check("no sideways scroll", await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth));

  const [chooser] = await Promise.all([page.waitForEvent("filechooser"), page.tap("#play")]);
  check("without a game, the button picks the file", chooser.isMultiple());

  const data = fs.readdirSync(path.join(demo, "data")).map((n) => path.join(demo, "data", n));
  await page.setInputFiles("#gameFile", [data[0]]);
  await page.waitForSelector("#problem:not([hidden])");
  check("an incomplete game is explained", /missing/.test(await page.textContent("#problem")));
  await page.setInputFiles("#gameFile", data);
  await page.waitForSelector("#play:text-is('Start')");
  await page.setInputFiles("#musicFile", [path.join(demo, "demo.cue"), path.join(demo, "demo.bin")]);
  await page.waitForFunction(() => /1 disc track/.test(document.getElementById("musicState").textContent));
  await page.waitForTimeout(300);
  await page.reload();
  await page.waitForSelector("#play:text-is('Start')");
  check("the files are kept over a reload", true);

  await page.tap("#play");
  await page.waitForFunction(() => App.frames > 60 || !document.getElementById("menu").hidden);
  if (await page.isVisible("#menu")) console.log(await page.textContent("#menuText"));
  const from = await page.evaluate(() => [App.frames, performance.now()]);
  await page.waitForTimeout(3000);
  const to = await page.evaluate(() => [App.frames, performance.now()]);
  const rate = (to[0] - from[0]) / (to[1] - from[1]) * 1000;
  check("50 frames a second", Math.abs(rate - 50) < 1.5, rate.toFixed(1));

  const pixels = () => page.evaluate(() => {
    const c = document.getElementById("screen"), d = c.getContext("2d").getImageData(0, 0, c.width, c.height).data, k = c.width / 320;
    const at = (x, y) => "#" + [0, 1, 2].map((i) => d[((y * k + (k >> 1)) * c.width + x * k + (k >> 1)) * 4 + i].toString(16).padStart(2, "0")).join("");
    let sx = 0, sy = 0, n = 0;
    for (let y = 0; y < c.height / k; ++y) for (let x = 0; x < 320; ++x) if (at(x, y) === "#ffff00") { sx += x; sy += y; ++n; }
    return { blit1: at(40, 60), blit2: at(170, 100), both: at(111, 80), sky: at(5, 5), low: at(5, 200), sprite: [sx / n, sy / n, n], rows: c.height / k, k };
  });
  const before = await pixels();
  check("the blitter and bitplanes", before.blit1 === "#ff6644" && before.blit2 === "#22aa99", JSON.stringify(before));
  check("the copper changes colour down the screen", before.sky === "#001133" && before.low === "#441100");
  check("the sprite", before.sprite[2] >= 240 && before.sprite[2] <= 256, before.sprite[2]);     // its corners are smoothed
  check("HD without a graphics chip: 2 times the size", before.k === 2);
  await page.screenshot({ path: path.join(shots, "portrait.png") });

  // Touch: the stick pushed right and down, then fire.
  const touch = await context.newCDPSession(page);
  const send = (type, points) => touch.send("Input.dispatchTouchEvent", { type, touchPoints: points });
  const s = await page.locator("#stick").boundingBox(), a = await page.locator("#a").boundingBox();
  const p0 = { x: s.x + s.width / 2, y: s.y + s.height / 2, id: 1 }, p1 = { ...p0, x: p0.x + 40, y: p0.y + 40 };
  const f = { x: a.x + a.width / 2, y: a.y + a.height / 2, id: 2 };
  await send("touchStart", [p0]);
  await send("touchMove", [p1]);
  await page.waitForTimeout(400);
  await send("touchStart", [p1, f]);
  await page.waitForTimeout(150);
  const both = await page.evaluate(() => [App.held.stick, App.held.a]);
  await page.screenshot({ path: path.join(shots, "touch.png") });
  await send("touchEnd", []);
  await page.waitForTimeout(100);
  const after = await pixels();
  check("the stick and fire at once", both[0] === 10 && both[1] === 16, both.join());
  check("the stick moves it right and down", after.sprite[0] > before.sprite[0] + 8 && after.sprite[1] > before.sprite[1] + 8, `${before.sprite} -> ${after.sprite}`);
  check("letting go stops", await page.evaluate(() => !App.held.stick && !App.held.a));

  // The end of a touch lost, as iOS does at times: nothing may stay held.
  await page.evaluate(() => {
    window.lose = false;
    for (const t of ["pointerup", "pointercancel", "lostpointercapture", "touchend", "touchcancel"]) addEventListener(t, (e) => { if (lose) e.stopImmediatePropagation(); }, true);
  });
  const held = () => page.evaluate(() => [App.held.stick, App.held.a].join());
  const lose = async (on) => { await page.evaluate((on) => { lose = on; }, on); };
  const lost = async (points) => { await lose(true); await send("touchEnd", points); await page.waitForTimeout(50); await lose(false); };
  const left = { ...p0, x: p0.x - 40, id: 3 };
  await send("touchStart", [p0]); await send("touchMove", [p1]);
  await lost([]);
  const jammed = await held();
  await send("touchStart", [f]);
  check("a touch elsewhere frees a stick whose finger was lost", jammed === "10,0" && await held() === "0,16", `${jammed} -> ${await held()}`);
  await lost([]);
  await send("touchStart", [{ ...p0, id: 3 }]); await send("touchMove", [left]);
  check("a new finger steers, and frees fire", await held() === "4,0", await held());
  await lost([]);
  await send("touchStart", [{ ...p0, id: 4 }]);
  check("and again on the stick itself", await held() === "0,0", await held());
  await send("touchMove", [{ ...p1, id: 4 }]);
  await page.evaluate(() => dispatchEvent(new Event("blur")));
  const blurred = await held();
  await send("touchMove", [{ ...p1, x: p1.x + 3, id: 4 }]); await send("touchMove", [{ ...p1, x: p1.x + 43, id: 4 }]);
  check("let go when the page is put away, and back with the finger still down", blurred === "0,0" && await held() === "8,0", `${blurred} ${await held()}`);
  await send("touchEnd", []);
  check("then nothing is held", await held() === "0,0");
  check("the steering hint goes once used", !(await page.isVisible("#steer")));
  const turn = { x: 100, y: p0.y, id: 6 };
  await send("touchStart", [turn]); await send("touchMove", [{ ...turn, x: 106 }]);
  const quick = await held();
  await send("touchMove", [{ ...turn, x: 170 }]); await send("touchMove", [{ ...turn, x: 148 }]);
  check("6 pixels steer, 22 back turn round", quick === "8,0" && await held() === "4,0", `${quick} ${await held()}`);
  await send("touchEnd", []);
  check("a tap within one frame still fires", await page.evaluate(() => {
    const a = document.getElementById("a"), at = a.getBoundingClientRect(), seen = [];
    const o = { bubbles: true, pointerId: 77, pointerType: "touch", clientX: at.x + 9, clientY: at.y + 9 };
    App.joystick();
    a.dispatchEvent(new PointerEvent("pointerdown", o)); a.dispatchEvent(new PointerEvent("pointerup", o));
    return App.joystick() === 16 && App.joystick() === 0;
  }));
  const top = { x: 60, y: 60, id: 5 };
  await send("touchStart", [top]); await send("touchMove", [{ ...top, y: 100 }]);
  check("steering over the picture", await held() === "2,0", await held());
  await send("touchEnd", []);

  const log = await page.evaluate(() => App.log.join(""));
  check("the overlay loads through the hook", /loaded Level3 \(64 bytes\) at \$088A4C/.test(log));
  check("fire starts the sound", /sound 0 on voice 0/.test(log));

  // The CD track: a 441 Hz tone on the left, from past its pregap.
  check("sound plays", await page.evaluate(() => App.Sound.context.state === "running" && App.Sound.peak > 0.1), String(await page.evaluate(() => App.Sound.peak)));
  // The tone loops, so its position comes back to 0: watch for it well in.
  const played = await page.waitForFunction(() => App.Music.at > 44100, null, { timeout: 8000 }).then(() => true, () => false);
  check("the disc's track plays", /CD play track 2/.test(log) && played);

  await page.tap("#pause");
  const paused = await page.evaluate(() => App.frames);
  await page.screenshot({ path: path.join(shots, "paused.png") });
  await page.waitForTimeout(300);
  check("pause holds the game", paused === await page.evaluate(() => App.frames));
  await page.tap("#resume");
  await page.waitForTimeout(300);
  check("resume goes on", paused < await page.evaluate(() => App.frames));

  await page.evaluate(() => { for (let i = 0; i < 5; ++i) { document.getElementById("pause").click(); document.getElementById("resume").click(); } });
  const r0 = await page.evaluate(() => [App.frames, performance.now()]);
  await page.waitForTimeout(1500);
  const r1 = await page.evaluate(() => [App.frames, performance.now()]);
  const again = (r1[0] - r0[0]) / (r1[1] - r0[1]) * 1000;
  check("quick pauses don't speed it up", Math.abs(again - 50) < 2.5, again.toFixed(1));
  await page.tap("#pause");
  await page.tap("#restart");
  await page.waitForFunction(() => App.running && App.frames > 20 && App.frames < 200);
  check("restart", /overlay|loaded Level3/.test(await page.evaluate(() => App.log.join(""))));

  await page.setViewportSize({ width: 844, height: 390 });
  await page.waitForTimeout(300);
  const box = await page.locator("#screen").boundingBox(), L = await page.locator("#stick").boundingBox(), O = await page.locator("#fire").boundingBox(), F = await page.locator("#a").boundingBox();
  check("landscape: the left half steers", L.x === 0 && L.y === 0 && L.width === 422 && L.height === 390 && O.x >= box.x + box.width - 1, JSON.stringify(L));
  check("landscape: the picture beside fire", box.height <= 390 && box.x >= 100 && F.x >= box.x + box.width - 1 && F.x + F.width <= 844, JSON.stringify({ box, F }));
  await page.screenshot({ path: path.join(shots, "landscape.png") });
  // The graphics chip's version, on Chromium's software one: the same pixels as the core's.
  await page.evaluate(() => localStorage.setItem("xenon2-gpu", "force"));
  await page.reload();
  await page.waitForSelector("#play:text-is('Start')");
  await page.tap("#play");
  await page.waitForFunction(() => App.frames > 60);
  const compare = () => page.evaluate(() => {
    const { canvas, gpu } = App, core = App.engine(), gl = gpu.gl, w = canvas.width, h = canvas.height, k = w / 320, rows = h / k;
    let s = 1, worst = 0;
    const at = core._malloc(320 * 256 * 4), noise = new Uint8Array(core.HEAPU8.buffer, at, 320 * rows * 4), got = new Uint8Array(w * h * 4);
    for (const kind of ["the game", "noise"]) {
      if (kind === "noise") for (let i = 0; i < noise.length; ++i) { if (i % 12 < 4) s = (Math.imul(s, 1103515245) + 12345) & 0x7fffffff; noise[i] = i % 4 === 3 ? 255 : (s >> (8 + 4 * (i % 4))) & 0xf0; }
      else noise.set(core.HEAPU8.subarray(core._web_screen(), core._web_screen() + noise.length));
      gpu.draw(noise, rows, k);
      gl.readPixels(0, 0, w, h, gl.RGBA, gl.UNSIGNED_BYTE, got);
      const p = k > 1 ? core._web_upscale(at, rows, k) : at, want = core.HEAPU8.subarray(p, p + got.length);
      for (let y = 0; y < h; ++y) for (let x = 0; x < w * 4; ++x) if (got[(h - 1 - y) * w * 4 + x] !== want[y * w * 4 + x]) ++worst;
    }
    core._free(at);
    return `${k} ${worst} ${gl.getError()}`;
  });
  check("the shader matches at 4 times", await compare() === "4 0 0", await compare());
  // Enhanced is the look to begin with: it changes the picture, and black stays near black.
  const looks = await page.evaluate(() => {
    const { gpu, canvas } = App, gl = gpu.gl, w = canvas.width, h = canvas.height, was = new Uint8Array(320 * (h / 4) * 4).map((_, i) => (i % 4 === 3 ? 255 : 0));
    for (let i = 4 * (320 * 40 + 100); i < 4 * (320 * 40 + 120); i += 4) was[i] = 255, was[i + 1] = 136;
    const at = (x, y, enhanced) => { gpu.draw(was, h / 4, 4, enhanced); const p = new Uint8Array(4); gl.readPixels(x * 4, h - 1 - y * 4, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, p); return p[0] + p[1] + p[2]; };
    return [at(110, 45, false), at(110, 45, true), at(250, 100, false), at(250, 100, true), gl.getError()];
  });
  check("Enhanced glows, and leaves space dark", looks[0] === 0 && looks[1] > 30 && looks[2] === 0 && looks[3] < 50 && looks[4] === 0, looks.join());
  const words = await page.textContent("#graphics");
  await page.tap("#pause"); await page.tap("#graphics"); await page.tap("#graphics"); await page.tap("#resume");
  check("the button goes through the looks", /Enhanced/.test(words) && await page.textContent("#graphics") === "Graphics: original", words);
  check("and as it is", await compare() === "1 0 0", await compare());
  await page.tap("#pause"); await page.tap("#graphics"); await page.tap("#resume");
  await page.evaluate(() => { window.lostGl = App.gpu.gl.getExtension("WEBGL_lose_context"); lostGl.loseContext(); });
  await page.waitForTimeout(300);
  await page.evaluate(() => lostGl.restoreContext());
  await page.waitForTimeout(300);
  check("the graphics chip lost and back", await compare() === "4 0 0", await compare());
  await page.screenshot({ path: path.join(shots, "gpu.png") });
  check("no script errors", !errors.length, errors.join("; "));
  await browser.close();
  console.log(bad ? `${bad} FAILED` : "page: all passed");
  process.exit(bad ? 1 : 0);
})().catch((e) => { console.error(e); process.exit(1); });
