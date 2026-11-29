const express = require('express');
const path = require('path');
const { pool, initDb } = require('./db');

const app = express();
const PORT = process.env.PORT || 3000;

app.use(express.json());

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
