const express = require('express');
const path = require('path');
const crypto = require('crypto');
const { pool, initDb } = require('./db');

const app = express();
const PORT = process.env.PORT || 3000;

// ============ CREDENZIALI FISSE ============
// Su Render: impostale come Environment Variables LOGIN_USER / LOGIN_PASSWORD
// (i valori sotto servono solo per prove in locale)
const LOGIN_USER = process.env.LOGIN_USER || 'admin';
const LOGIN_PASSWORD = process.env.LOGIN_PASSWORD || 'rover2026';
const SESSION_SECRET = process.env.SESSION_SECRET || 'bear-session-secret';
const SESSION_DAYS = 7;

app.use(express.json());

// ============ SESSIONE (cookie firmato) ============
function hmac(data) {
  return crypto.createHmac('sha256', SESSION_SECRET).update(data).digest('hex');
}

function createToken() {
  const ts = Date.now().toString();
  return `${ts}.${hmac(ts)}`;
}

function isValidToken(token) {
  if (!token || !token.includes('.')) return false;
  const [ts, sig] = token.split('.');
  if (hmac(ts) !== sig) return false;                       // firma non valida
  const age = Date.now() - Number(ts);
  return age > 0 && age < SESSION_DAYS * 86400000;          // non scaduto
}

function parseCookies(req) {
  const out = {};
  (req.headers.cookie || '').split(';').forEach(p => {
    const i = p.indexOf('=');
    if (i > -1) out[p.slice(0, i).trim()] = decodeURIComponent(p.slice(i + 1).trim());
  });
  return out;
}

// Middleware: blocca tutto ciò che richiede login
function requireAuth(req, res, next) {
  const token = parseCookies(req).session;
  if (isValidToken(token)) return next();
  if (req.path.endsWith('.html') || req.path === '/') {
    return res.redirect('/login.html');          // pagine: rimanda al login
  }
  res.status(401).json({ error: 'Non autenticato' });  // API: 401
}

// Login
app.post('/api/login', (req, res) => {
  const { username, password } = req.body || {};
  if (username === LOGIN_USER && password === LOGIN_PASSWORD) {
    return res
      .cookie('session', createToken(), {
        httpOnly: true,
        maxAge: SESSION_DAYS * 86400000,
        sameSite: 'lax',
      })
      .json({ ok: true });
  }
  res.status(401).json({ error: 'Credenziali errate' });
});

// Logout
app.post('/api/logout', (req, res) => {
  res.clearCookie('session').json({ ok: true });
});

// Verifica sessione (utile alla pagina per sapere se è loggata)
app.get('/api/session', (req, res) => {
  const ok = isValidToken(parseCookies(req).session);
  res.json({ authenticated: ok });
});


// Pagina protetta: movimento richiede login
app.get('/movimento.html', requireAuth, (req, res) => {
  res.sendFile(path.join(__dirname, 'public', 'movimento.html'));
});

// Cartella con le pagine statiche (Bear.html, css, js, immagini...)
app.use(express.static(path.join(__dirname, 'public')));

// Pagina iniziale
app.get('/', (req, res) => {
  res.sendFile(path.join(__dirname, 'public', 'index.html'));
});

// ---- API Database ----

// Salva una lettura sensori (la chiama l'Arduino)
// POST /api/readings  body: { temperature, humidity, light, distance }
app.post('/api/readings', async (req, res) => {
  try {
    const { sensor_name, temperature, humidity, light, distance } = req.body;
    const result = await pool.query(
      `INSERT INTO sensor_readings (sensor_name, temperature, humidity, light, distance)
       VALUES ($1, $2, $3, $4, $5) RETURNING *`,
      [sensor_name ?? null, temperature ?? null, humidity ?? null, light ?? null, distance ?? null]
    );
    res.status(201).json(result.rows[0]);
  } catch (err) {
    console.error('Errore INSERT:', err.message);
    res.status(500).json({ error: 'Errore salvataggio lettura' });
  }
});

// Ultime letture (per visualizzarle nel sito)
// GET /api/readings?limit=50
app.get('/api/readings', async (req, res) => {
  try {
    const limit = Math.min(parseInt(req.query.limit, 10) || 50, 500);
    const result = await pool.query(
      'SELECT * FROM sensor_readings ORDER BY created_at DESC LIMIT $1',
      [limit]
    );
    res.json(result.rows);
  } catch (err) {
    console.error('Errore SELECT:', err.message);
    res.status(500).json({ error: 'Errore lettura dati' });
  }
});

// ---- API Motori ----

const VALID_DIRS = ['AVANTI', 'INDIETRO', 'SINISTRA', 'DESTRA', 'STOP'];

// Salva il comando di movimento (lo chiama il sito quando premi un pulsante)
// POST /api/motors  body: { direction: "AVANTI" }   → richiede login
app.post('/api/motors', requireAuth, async (req, res) => {
  try {
    const { direction } = req.body;
    if (!VALID_DIRS.includes(direction)) {
      return res.status(400).json({ error: 'Direzione non valida' });
    }
    const result = await pool.query(
      'INSERT INTO motor_commands (direction) VALUES ($1) RETURNING *',
      [direction]
    );
    res.status(201).json(result.rows[0]);
  } catch (err) {
    console.error('Errore INSERT motori:', err.message);
    res.status(500).json({ error: 'Errore salvataggio comando' });
  }
});

// Ultimo comando inviato (lo legge l'ESP32 in loop)
// GET /api/motors
app.get('/api/motors', async (req, res) => {
  try {
    const result = await pool.query(
      'SELECT direction, created_at FROM motor_commands ORDER BY id DESC LIMIT 1'
    );
    if (result.rows.length === 0) {
      return res.json({ direction: 'STOP', created_at: null });
    }
    res.json(result.rows[0]);
  } catch (err) {
    console.error('Errore SELECT motori:', err.message);
    res.status(500).json({ error: 'Errore lettura comando' });
  }
});

// ---- API Dispositivi (stato connessione) ----

// L'ESP32 si annuncia periodicamente qui (senza login: è una macchina)
// POST /api/devices/heartbeat  body: { name: "ESP32-rover", ip: "..." }
const HEARTBEAT_ONLINE_MS = 15000;   // connesso se visto negli ultimi 15s

app.post('/api/devices/heartbeat', async (req, res) => {
  try {
    const { name, ip } = req.body || {};
    if (!name) return res.status(400).json({ error: 'name mancante' });
    await pool.query(
      `INSERT INTO devices (name, ip, last_seen) VALUES ($1, $2, now())
       ON CONFLICT (name) DO UPDATE SET ip = EXCLUDED.ip, last_seen = now()`,
      [name, ip || null]
    );
    res.json({ ok: true });
  } catch (err) {
    console.error('Errore heartbeat:', err.message);
    res.status(500).json({ error: 'Errore heartbeat' });
  }
});

// Lista dispositivi con stato online/offline (la legge il sito)
// GET /api/devices
app.get('/api/devices', async (req, res) => {
  try {
    const result = await pool.query(
      'SELECT name, ip, last_seen FROM devices ORDER BY last_seen DESC'
    );
    const now = Date.now();
    const devices = result.rows.map(d => ({
      name: d.name,
      ip: d.ip,
      last_seen: d.last_seen,
      online: now - new Date(d.last_seen).getTime() < HEARTBEAT_ONLINE_MS,
    }));
    res.json(devices);
  } catch (err) {
    console.error('Errore dispositivi:', err.message);
    res.status(500).json({ error: 'Errore lettura dispositivi' });
  }
});

// ---- API Telecamera (ESP32-CAM) ----

// La CAM invia qui i frame JPEG (raw binary)
// POST /api/camera?name=ESP32-CAM&ip=x.x.x.x  body: bytes JPEG
// La risposta contiene il livello torcia → un solo collegamento
// TLS per tutto (frame + LED + presenza dispositivo)
let lastFrame = null;                 // { data: Buffer, ts: number }
const FRAME_MAX_AGE = 15000;          // frame considerato "vivo" per 15s
let frameTimes = [];                  // timestamp recenti → calcolo FPS
let camSyncAt = 0;                    // throttle aggiornamento devices

app.post('/api/camera', express.raw({ type: 'image/jpeg', limit: '3mb' }), async (req, res) => {
  if (!req.body || !req.body.length) {
    return res.status(400).json({ error: 'frame vuoto' });
  }
  lastFrame = { data: req.body, ts: Date.now() };
  frameTimes.push(lastFrame.ts);
  if (frameTimes.length > 60) frameTimes.shift();

  // Presenza dispositivo "gratuita": viaggia con ogni frame
  // (sostituisce l'heartbeat separato della CAM)
  const dev = req.query.name;
  if (dev && Date.now() - camSyncAt > 5000) {
    camSyncAt = Date.now();
    pool.query(
      `INSERT INTO devices (name, ip, last_seen) VALUES ($1, $2, now())
       ON CONFLICT (name) DO UPDATE SET ip = EXCLUDED.ip, last_seen = now()`,
      [dev, req.query.ip || null]
    ).catch(err => console.error('Sync device da frame:', err.message));
  }

  // Il livello torcia torna nella risposta: la CAM non deve fare
  // richieste separate per controllare il LED
  res.json({ ok: true, bytes: req.body.length, led: camLedLevel });
});

// Ultimo frame catturato (lo mostra il sito)
// GET /api/camera  → image/jpeg
app.get('/api/camera', (req, res) => {
  if (!lastFrame) return res.status(404).json({ error: 'nessun frame' });
  res.set('Content-Type', 'image/jpeg');
  res.set('Cache-Control', 'no-store');
  res.set('X-Timestamp', String(lastFrame.ts));
  res.send(lastFrame.data);
});

// Stato telecamera
// GET /api/camera/status  → { online, age_ms, bytes, fps }
app.get('/api/camera/status', (req, res) => {
  if (!lastFrame) return res.json({ online: false, age_ms: null, bytes: 0, fps: 0 });
  const age = Date.now() - lastFrame.ts;
  // FPS = quanti frame negli ultimi 3 secondi
  const cutoff = Date.now() - 3000;
  const recent = frameTimes.filter(t => t >= cutoff);
  const fps = recent.length >= 2
    ? Math.round((recent.length - 1) * 1000 / (recent[recent.length - 1] - recent[0]) * 10) / 10
    : 0;
  res.json({ online: age < FRAME_MAX_AGE, age_ms: age, bytes: lastFrame.data.length, fps });
});

// Flusso continuo MJPEG: il browser apre UNA volta questo URL e il
// server spinge ogni frame non appena arriva dall'ESP32
// (molto più fluido del polling: niente attese tra un frame e l'altro)
app.get('/api/camera/stream', (req, res) => {
  res.set('Content-Type', 'multipart/x-mixed-replace; boundary=frame');
  res.set('Cache-Control', 'no-store');
  res.set('Connection', 'keep-alive');

  let lastSentTs = 0;
  const iv = setInterval(() => {
    if (!lastFrame || lastFrame.ts === lastSentTs) return;
    lastSentTs = lastFrame.ts;
    res.write(`--frame\r\nContent-Type: image/jpeg\r\nContent-Length: ${lastFrame.data.length}\r\n\r\n`);
    res.write(lastFrame.data);
    res.write('\r\n');
  }, 40);   // controllo ogni 40ms → latenza massima 40ms

  req.on('close', () => clearInterval(iv));
});

// ---- Torcia LED dell'ESP32-CAM ----
// Il sito imposta l'intensità, la CAM la legge e la applica al LED
let camLedLevel = 0;                  // 0-255

// POST /api/camera/led  body: { level: 0-255 }
app.post('/api/camera/led', (req, res) => {
  const lvl = parseInt(req.body && req.body.level, 10);
  if (isNaN(lvl) || lvl < 0 || lvl > 255) {
    return res.status(400).json({ error: 'level deve essere 0-255' });
  }
  camLedLevel = lvl;
  res.json({ ok: true, level: camLedLevel });
});

// GET /api/camera/led  → { level }  (la CAM fa polling qui)
app.get('/api/camera/led', (req, res) => {
  res.json({ level: camLedLevel });
});

// Health check
app.get('/api/health', async (req, res) => {
  try {
    await pool.query('SELECT 1');
    res.json({ status: 'ok', db: 'connessa' });
  } catch {
    res.status(500).json({ status: 'error', db: 'non connessa' });
  }
});

// Avvia il server (crea prima la tabella)
initDb()
  .then(() => app.listen(PORT, () => console.log(`BEAR server avviato sulla porta ${PORT}`)))
  .catch((err) => {
    console.error('Errore inizializzazione DB:', err.message);
    process.exit(1);
  });
