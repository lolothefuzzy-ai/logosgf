const { chromium } = require('playwright'); const fs = require('fs');
const [,, base, mode, ...files] = process.argv;   // files: name.lgf:f1,f2
(async () => {
  const b = await chromium.launch({ args: ['--use-angle=swiftshader', '--enable-unsafe-swiftshader'] }); const p = await b.newPage(); const errs = [];
  p.on('pageerror', e => errs.push(e.message)); p.on('console', m => { if (m.type() === 'error' && !/GL Driver|404/.test(m.text())) errs.push(m.text()); });
  for (const spec of files) {
    const [f, fl] = spec.split(':'); const frames = fl.split(',').map(Number);
    await p.goto(base + (mode ? '?' + mode : '')); await p.setInputFiles('#file', f);
    await p.waitForFunction(() => window.lgfPlayer && !window.lgfPlayer.playing || (window.lgfPlayer && window.lgfPlayer.err), null, { timeout: 120000 });
    const info = await p.evaluate(() => ({ draw: window.lgfPlayer.draw, threads: window.lgfPlayer.threads, fmt: window.lgfPlayer.format, err: window.lgfPlayer.err, shown: window.lgfPlayer.shown + 1 }));
    for (const fr of frames) {
      await p.evaluate(fr => { window.lgfPlayer.playing = false; window.lgfPlayer.seekTo(fr); }, fr);
      await p.waitForFunction(fr => window.lgfPlayer.shown === fr && !window.lgfPlayer.seeking, fr, { timeout: 60000 });
      const b64 = await p.evaluate(() => { const cv = document.getElementById('cv'), o = document.createElement('canvas'); o.width = cv.width; o.height = cv.height;
        const x = o.getContext('2d'); x.drawImage(cv, 0, 0); const d = x.getImageData(0, 0, o.width, o.height).data, r = new Uint8Array(o.width * o.height * 3);
        for (let i = 0, j = 0; i < d.length; i += 4) { r[j++] = d[i]; r[j++] = d[i + 1]; r[j++] = d[i + 2]; }
        let s = ''; for (let i = 0; i < r.length; i += 32768) s += String.fromCharCode.apply(null, r.subarray(i, i + 32768)); return btoa(s); });
      fs.writeFileSync(`cap_${f}_${fr}_${mode || 'gl'}.rgb`, Buffer.from(b64, 'base64'));
    }
    console.log(JSON.stringify({ file: f, mode: mode || 'gl', ...info }));
  }
  console.log('page errors:', errs.join(' | ') || 'none'); await b.close();
})();
