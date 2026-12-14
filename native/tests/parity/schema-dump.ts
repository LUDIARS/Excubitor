// Node's side of schema-parity.mjs: applyMigrations (src/db/schema.ts) and the colab journal
// (src/colab/journal.ts) on the given SQLite file, as the backend does when it opens the database.
import Database from 'better-sqlite3';
import { applyMigrations } from '../../../src/db/schema.js';
import { ColabJournal } from '../../../src/colab/journal.js';

const file = process.argv[2];
if (!file) throw new Error('usage: schema-dump.ts <file>');
const db = new Database(file);
applyMigrations(db);
new ColabJournal(db);
db.close();
