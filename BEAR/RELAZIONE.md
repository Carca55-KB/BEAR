# BEAR — Relazione sul progetto

## 1. Cos'è
Sito web full-stack ospitato su **Render.com** che mostra contenuti (rover lunari) e una
dashboard con le letture di sensori Arduino salvate su un **database PostgreSQL**.

## 2. Struttura

```
BEAR/
├── package.json     → dipendenze (express, pg) e script di avvio
├── server.js        → server web + API REST
├── db.js            → connessione al database + creazione tabella
├── render.yaml      → configurazione deploy
└── public/          → pagine statiche (HTML/CSS/JS)
    ├── index.html   → homepage
    ├── dati.html    → dashboard sensori
    └── Bear.html    → pagina secondaria
```

**Architettura a 3 livelli:**
1. **Presentazione** → pagine HTML in `public/`
2. **Applicazione** → `server.js` (Node.js/Express) gestisce richieste e API
3. **Dati** → PostgreSQL, accessibile solo tramite le API

## 3. Come funziona il flusso

```
Sensore Arduino ──POST /api/readings──► server.js ──INSERT──► database
                                                                  │
Browser (dashboard) ◄──GET /api/readings── server.js ◄──SELECT────┘
```

- **GET /api/health** → verifica la connessione al database
- **POST /api/readings** → salva una lettura (JSON: sensor_name, temperature, humidity, light, distance)
- **GET /api/readings?limit=50** → restituisce le ultime letture

## 4. Database — teoria

**PostgreSQL**, DBMS relazionale: i dati sono in tabelle (righe × colonne).

**Tabella `sensor_readings`:**

| Colonna | Tipo | Significato |
|---|---|---|
| id | SERIAL PRIMARY KEY | identificativo unico di ogni riga |
| sensor_name | TEXT | nome del sensore |
| temperature | NUMERIC(5,2) | temperatura (°C) |
| humidity | NUMERIC(5,2) | umidità (%) |
| light | NUMERIC(7,2) | intensità di luce |
| distance | NUMERIC(6,2) | distanza (cm) |
| created_at | TIMESTAMPTZ | data/ora della lettura (automatica) |

**Concetti chiave:**
- **Chiave primaria (id)**: valore unico, non nullo, identifica la riga
- **Query SQL**: `INSERT` per scrivere, `SELECT` per leggere
- **Query parametrizzate** (`$1, $2...`): i valori sono separati dal codice SQL → previene le **SQL injection**
- **DATABASE_URL**: stringa di connessione con credenziali, tenuta solo nelle
  variabili d'ambiente di Render, **mai** nel codice sorgente

**Perché non un file JSON/SQLite:** su Render il filesystem è temporaneo (i dati
si perdono ad ogni deploy); il database è un servizio persistente, concorrente e sicuro.

## 5. Sicurezza
- Credenziali del DB solo in Environment Variable
- Il sito espone API JSON, mai l'accesso diretto al database
- CORS/base: solo il server conosce `DATABASE_URL`

## 6. Deploy
1. Codice pushato su **GitHub**
2. **Render** rileva il commit → esegue `npm install` + `npm start`
3. PostgreSQL gestito sempre da Render, collegato via `DATABASE_URL`
