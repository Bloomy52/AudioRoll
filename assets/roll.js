// The falling piano roll behind the hero.
(() => {
  // One color per part. The first five are Theme.accent, cyan, violet, coral and mint.
  // Marigold is left out: it belongs to the main button.
  const COLORS = {
    pink: "#ff4fa3", cyan: "#4fe3ff", violet: "#7c5cff", coral: "#ff8a75", mint: "#7ee8b0",
    blue: "#3d8bff", magenta: "#d45cff", lime: "#b9f25c", teal: "#12998c", red: "#ff4d5e",
  };
  const LOOK_AHEAD = 1.5;    // seconds a note takes to fall to the keyboard (the app resets to 1)

  // The notes themselves are in song.js.
  const sixteenth = 60 / SONG.bpm / 4;   // in seconds
  const songLength = SONG.sixteenths * sixteenth;
  const song = SONG.parts.flatMap(part => part.notes.trim().split(/\s+/).map(text => {
    const [at, key, len] = text.split(":").map(Number);
    return { at, key, len, color: COLORS[part.color], phone: part.phone };
  }));

  // ---- Layout ----
  const canvas = document.querySelector(".roll");
  const stage = canvas.parentElement;
  const button = document.querySelector(".pause");
  const ctx = canvas.getContext("2d");
  const isBlack = key => [1, 3, 6, 8, 10].includes(key % 12);
  let width, height, keysTop, whiteWidth, keys, notes;

  function layout() {
    const ratio = Math.min(devicePixelRatio || 1, 2);
    width = stage.clientWidth;
    height = stage.clientHeight;
    canvas.width = Math.round(width * ratio);
    canvas.height = Math.round(height * ratio);
    ctx.setTransform(ratio, 0, 0, ratio, 0, 0);
    keysTop = height - parseFloat(getComputedStyle(stage).paddingBottom);

    // Same-key notes that would overlap are dropped.
    notes = [];
    for (const note of song) {
      if (width < 640 && !note.phone) continue;
      const clash = notes.some(n => n.key === note.key && n.at < note.at + note.len && note.at < n.at + n.len);
      if (!clash) notes.push(note);
    }

    // Only the keys these notes use, from white key to white key, stretched across the full width.
    let low = Math.min(...notes.map(n => n.key)), high = Math.max(...notes.map(n => n.key));
    if (isBlack(low)) low--;
    if (isBlack(high)) high++;
    let whiteCount = 0;
    for (let key = low; key <= high; key++) if (!isBlack(key)) whiteCount++;
    whiteWidth = width / whiteCount;
    keys = new Map();
    let whites = 0;
    for (let key = low; key <= high; key++) {
      const black = isBlack(key);
      const w = black ? whiteWidth * 0.6 : whiteWidth;
      keys.set(key, { black, w, x: black ? whites * whiteWidth - w / 2 : whites * whiteWidth });
      if (!black) whites++;
    }
  }

  // ---- Drawing ----
  function bar(x, y, w, h, r) {
    ctx.beginPath();
    ctx.roundRect(x, y, w, h, r);
    ctx.fill();
  }

  function draw(time) {
    ctx.clearRect(0, 0, width, height);
    const speed = keysTop / LOOK_AHEAD;
    const lit = new Map();      // key -> how brightly it is lit and how far it is down
    const strikes = [];         // notes that have just landed

    // A faint line at every C, as in the app.
    ctx.fillStyle = "#2d2760";
    for (const [key, k] of keys) if (key % 12 === 0 && k.x > 0) ctx.fillRect(Math.round(k.x), 0, 1, keysTop);

    ctx.save();
    ctx.beginPath();
    ctx.rect(0, 0, width, keysTop);
    ctx.clip();
    for (const note of notes) {
      const k = keys.get(note.key);
      const length = note.len * sixteenth;
      const h = length * speed - 4;
      for (const start of [note.at * sixteenth - songLength, note.at * sixteenth, note.at * sixteenth + songLength]) {
        const bottom = keysTop - (start - time) * speed;
        const since = time - start - length;   // seconds since the key was let go
        if (since >= 0 && since < 0.3) light(note, 0.45 * (1 - since / 0.3), Math.max(0, 1 - since / 0.12));
        if (bottom < 0 || bottom - h > keysTop) continue;
        const inset = k.black ? 0 : k.w * 0.14;
        const sounding = bottom >= keysTop;
        ctx.fillStyle = note.color;
        if (sounding) {
          const age = time - start;
          light(note, 1 - age / length * 0.55, Math.min(1, age / 0.05));
          if (age < 0.45) strikes.push({ x: k.x + k.w / 2, age: age / 0.45, color: note.color, seed: note.key + note.at });
          ctx.shadowColor = note.color;
          ctx.shadowBlur = 26;
        }
        ctx.globalAlpha = sounding ? 1 : 0.82;
        bar(k.x + inset, bottom - h, k.w - inset * 2, h, Math.min(7, k.w * 0.25));
        ctx.shadowBlur = 0;
        if (sounding) {   // sounding notes brighten toward white
          ctx.globalAlpha = 0.35;
          ctx.fillStyle = "#fff";
          bar(k.x + inset, bottom - h, k.w - inset * 2, h, Math.min(7, k.w * 0.25));
        }
        ctx.globalAlpha = 1;
      }
    }
    strikes.forEach(drawStrike);
    ctx.restore();

    drawKeys(lit);

    function light(note, strength, down) {
      const now = lit.get(note.key);
      if (!now || now.strength < strength) lit.set(note.key, { color: note.color, strength, down });
    }
  }

  // A flash and a few sparks where a note meets its key.
  function drawStrike({ x, age, color, seed }) {
    const size = whiteWidth * (0.8 + age * 1.3);
    const flash = ctx.createRadialGradient(x, keysTop, 0, x, keysTop, size);
    flash.addColorStop(0, color);
    flash.addColorStop(1, color + "00");
    ctx.globalAlpha = (1 - age) * 0.75;
    ctx.fillStyle = flash;
    ctx.fillRect(x - size, keysTop - size, size * 2, size);
    ctx.fillStyle = "#e4e8ff";
    for (let i = 0; i < 5; i++) {
      const spread = Math.sin(seed * 7.3 + i * 2.4);
      const rise = 0.6 + 0.4 * Math.cos(seed * 3.1 + i * 4.7);
      const y = keysTop - whiteWidth * 2 * rise * age * (2 - age);
      ctx.beginPath();
      ctx.arc(x + spread * whiteWidth * 1.1 * age, y, 2.2 * (1 - age) + 0.4, 0, Math.PI * 2);
      ctx.fill();
    }
    ctx.globalAlpha = 1;
  }

  function drawKeys(lit) {
    const tall = height - keysTop;
    ctx.fillStyle = "#070612";
    ctx.fillRect(0, keysTop, width, tall);
    for (const black of [false, true]) {
      for (const [key, k] of keys) {
        if (k.black !== black) continue;
        const h = black ? tall * 0.62 : tall;
        const x = k.x + (black ? 0 : 0.75), w = k.w - (black ? 0 : 1.5);
        const light = lit.get(key);
        const down = light ? light.down : 0;
        const shape = (fill, alpha = 1, dh = 0) => {
          ctx.globalAlpha = alpha;
          ctx.fillStyle = fill;
          ctx.beginPath();
          ctx.roundRect(x, keysTop, w, h - dh, [0, 0, 5, 5]);
          ctx.fill();
          ctx.globalAlpha = 1;
        };
        if (black) {
          shape("#070612");
          shape("#1c1840", 1, 9 - 8 * down);   // the lip shrinks as the key goes down
        } else {
          shape("#b4bef0");
          shape("#e4e8ff", 1, 8 - 8 * down);
        }
        if (light) {
          const glow = ctx.createLinearGradient(0, keysTop, 0, keysTop + h);
          glow.addColorStop(0, light.color);
          glow.addColorStop(1, light.color + "90");
          shape(glow, Math.min(1, light.strength * 1.15), (black ? 9 : 8) * (1 - down));
        }
        if (key % 12 === 0 && whiteWidth > 24) {
          ctx.fillStyle = "#2c3f9e";
          ctx.font = '600 11px "Figtree", sans-serif';
          ctx.textAlign = "center";
          ctx.fillText("C" + (key / 12 - 1), k.x + k.w / 2, height - 16 + 5 * down);
        }
      }
    }
  }

  // ---- Playback: stops when paused, off screen, or when the visitor prefers reduced motion ----
  const reduced = matchMedia("(prefers-reduced-motion: reduce)");
  let time = SONG.stillAt, last = 0, frame = 0, paused = false, onScreen = true;

  function tick(now) {
    if (last) time = (time + Math.min((now - last) / 1000, 0.1)) % songLength;
    last = now;
    draw(time);
    frame = requestAnimationFrame(tick);
  }
  function update() {
    cancelAnimationFrame(frame);
    last = 0;
    button.hidden = reduced.matches;
    button.textContent = paused ? "Play" : "Pause";
    button.setAttribute("aria-label", (paused ? "Play" : "Pause") + " the piano roll animation");
    if (reduced.matches) draw(time = SONG.stillAt);
    else if (paused || !onScreen) draw(time);
    else frame = requestAnimationFrame(tick);
  }

  button.addEventListener("click", () => { paused = !paused; update(); });
  reduced.addEventListener("change", update);
  new IntersectionObserver(([entry]) => { onScreen = entry.isIntersecting; update(); }).observe(stage);
  new ResizeObserver(() => { layout(); draw(time); }).observe(stage);
  document.fonts.ready.then(() => draw(time));
  layout();
  update();
})();
