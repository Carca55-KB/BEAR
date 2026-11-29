const { Pool } = require('pg');

// DATABASE_URL viene iniettato automaticamente da Render quando colleghi il database
const pool = new Pool({
  connectionString: process.env.DATABASE_URL,
  ssl: process.env.NODE_ENV === 'production' ? { rejectUnauthorized: false } : false,
});

// Crea la tabella se non esiste (idempotente)
async function initDb() {
  await pool.query(`
    CREATE TABLE IF NOT EXISTS sensor_readings (
      id SERIAL PRIMARY KEY,
      sensor_name TEXT,
      temperature NUMERIC(5,2),
      humidity NUMERIC(5,2),
      light NUMERIC(7,2),
      distance NUMERIC(6,2),
      created_at TIMESTAMPTZ NOT NULL DEFAULT now()
    );
    ALTER TABLE sensor_readings ADD COLUMN IF NOT EXISTS sensor_name TEXT;
  `);
}

module.exports = { pool, initDb };
