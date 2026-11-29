const express = require('express');
const path = require('path');

const app = express();
const PORT = process.env.PORT || 3000;

// Cartella con le pagine statiche (Bear.html, css, js, immagini...)
app.use(express.static(path.join(__dirname, 'public')));

// Pagina iniziale
app.get('/', (req, res) => {
  res.sendFile(path.join(__dirname, 'public', 'index.html'));
});

// Esempio di endpoint API (da usare se serve)
app.get('/api/health', (req, res) => {
  res.json({ status: 'ok' });
});

app.listen(PORT, () => {
  console.log(`BEAR server avviato sulla porta ${PORT}`);
});
