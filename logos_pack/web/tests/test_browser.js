// Browser part of test_app.py (run by it): drives the test window and the player in headless Chromium.
//   node test_browser.js BASE_URL video_to_upload rgb_job_id damaged.lgf capture_dir [job_id_with_a_hostile_name]
// Prints one JSON line per step; canvas captures (RGB, 3 bytes per pixel) go to capture_dir/<mode>_<frame>.rgb.
const { chromium } = require('playwright');
const fs = require('fs'), path = require('path');
const [, , BASE, VIDEO, RGBJOB, DAMAGED, CAP, EVILJOB] = process.argv;
const done = () => window.lgfPlayer && ((window.lgfPlayer.eof && !window.lgfPlayer.playing && !window.lgfPlayer.inflight) || window.lgfPlayer.err);
(async () => {
  // swiftshader: WebGL without a GPU (headless servers, CI)
  const b = await chromium.launch({ args: ['--use-angle=swiftshader', '--enable-unsafe-swiftshader'] });
  const p = await b.newPage({ viewport: { width: 1280, height: 900 } });
  const errors = [];
  p.on('pageerror', e => errors.push(e.message));
  p.on('console', m => { if (m.type() === 'error' && !/GL Driver|GPU stall|favicon/.test(m.text())) errors.push(m.text()); });
  const emit = o => console.log(JSON.stringify(o));

  // 1. test window: choose a file, encode, wait for the verified result
  await p.goto(BASE + '/');
  await p.setInputFiles('#file', VIDEO);
  await p.waitForSelector('#srccard:not(.hide)', { timeout: 120000 });
  const plan = await p.$eval('#plan', e => e.innerText);
  await p.click('#go');
  await p.waitForFunction(() => ['Done', 'Failed'].includes(document.getElementById('stage').textContent), null, { timeout: 600000 });
  const stage = await p.$eval('#stage', e => e.textContent);
  const result = (await p.$eval('#tiles', e => e.innerText)) + ' ' + (await p.$eval('#pmsg', e => e.innerText));
  emit({ window: { plan: plan.replace(/\s+/g, ' '), stage, result: result.replace(/\s+/g, ' ') } });
  if (CAP) await p.screenshot({ path: path.join(CAP, 'test_window.png'), fullPage: true });

  // 2. the result's "play" link: the player streams the job's file to the end
  const href = await p.$eval('#play', e => e.getAttribute('href'));
  await p.goto(BASE + href);
  await p.waitForFunction(done, null, { timeout: 300000 });
  emit({ play: await p.evaluate(() => { const s = window.lgfPlayer; return { shown: s.shown + 1, err: s.err, draw: s.draw, threads: s.threads, stalls: s.behind }; }) });
  if (CAP) await p.screenshot({ path: path.join(CAP, 'player.png'), fullPage: true });

  // 3. seeks on an RGB file (drawn 1:1): WebGL, the 2D canvas fallback, one decoder thread
  for (const [mode, q] of [['gl', ''], ['2d', '&draw=2d'], ['t1', '&threads=1']]) {
    await p.goto(`${BASE}/player?src=${encodeURIComponent('/files/' + RGBJOB + '/out.lgf')}${q}`);
    await p.waitForFunction(done, null, { timeout: 300000 });
    const frames = [29, 0, 13];
    for (const fr of frames) {
      await p.evaluate(fr => { window.lgfPlayer.playing = false; window.lgfPlayer.seekTo(fr); }, fr);
      await p.waitForFunction(fr => window.lgfPlayer.shown === fr && !window.lgfPlayer.seeking, fr, { timeout: 60000 });
      const b64 = await p.evaluate(() => {
        const cv = document.getElementById('cv'), o = document.createElement('canvas'); o.width = cv.width; o.height = cv.height;
        const x = o.getContext('2d'); x.drawImage(cv, 0, 0);
        const d = x.getImageData(0, 0, o.width, o.height).data, r = new Uint8Array(o.width * o.height * 3);
        for (let i = 0, j = 0; i < d.length; i += 4) { r[j++] = d[i]; r[j++] = d[i + 1]; r[j++] = d[i + 2]; }
        let s = ''; for (let i = 0; i < r.length; i += 32768) s += String.fromCharCode.apply(null, r.subarray(i, i + 32768));
        return btoa(s);
      });
      fs.writeFileSync(path.join(CAP, `${mode}_${fr}.rgb`), Buffer.from(b64, 'base64'));
    }
    emit({ ['seek_' + mode]: frames });
  }

  // 4. a damaged file opened from disk: the damaged frame is skipped to the next keyframe, playback goes on
  await p.goto(BASE + '/player');
  await p.setInputFiles('#file', DAMAGED);
  await p.waitForFunction(done, null, { timeout: 300000 });
  emit({ damaged: await p.evaluate(() => { const s = window.lgfPlayer; return { shown: s.shown + 1, skipped: s.skipped || 0, note: s.note, err: s.err }; }) });

  // 5. the job list with a hostile file name (markup in the name): shown as text, nothing injected
  if (EVILJOB) {
    let alerted = false; p.on('dialog', d => { alerted = true; d.dismiss(); });
    await p.goto(BASE + '/');
    await p.waitForFunction(() => document.querySelectorAll('#jobs tr').length > 1, null, { timeout: 30000 });
    await p.waitForTimeout(500);
    emit({ joblist: await p.evaluate(() => ({ imgs: document.querySelectorAll('#jobs img').length,
      literal: document.getElementById('jobs').innerText.includes('<img src=x onerror=alert(1)>') })).then(r => ({ ...r, alert: alerted })) });
  }

  emit({ errors });
  await b.close();
})().catch(e => { console.error(e.stack || String(e)); process.exit(1); });
