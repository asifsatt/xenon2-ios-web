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
  check("HD: 4 times the size", before.k === 4);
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
  const box = await page.locator("#screen").boundingBox(), L = await page.locator("#stick").boundingBox(), F = await page.locator("#a").boundingBox();
  check("landscape: the picture between the controls", box.height <= 390 && box.x >= L.x + L.width - 1 && F.x >= box.x + box.width - 1 && F.x + F.width <= 844, JSON.stringify({ box, F }));
  await page.screenshot({ path: path.join(shots, "landscape.png") });
  check("no script errors", !errors.length, errors.join("; "));
  await browser.close();
  console.log(bad ? `${bad} FAILED` : "page: all passed");
  process.exit(bad ? 1 : 0);
})().catch((e) => { console.error(e); process.exit(1); });
