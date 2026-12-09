// Run by the integration test with `node --test` and TEST_DATABASE_URL / TEST_KVS_URL.
import assert from 'node:assert/strict';
import { test } from 'node:test';
import { Redis } from 'ioredis';
import postgres from 'postgres';
import { useKeyPrefix, useTestDatabase } from '../../src/node-test.js';

const db = useTestDatabase({
  template: {
    key: process.env.FIXTURE_TEMPLATE_KEY,
    migrate: async (url) => {
      const sql = postgres(url, { max: 1, onnotice: () => {} });
      await sql`CREATE TABLE notes (id integer PRIMARY KEY, body text NOT NULL)`;
      await sql.end();
    },
  },
});
const kvs = useKeyPrefix({ namespace: 'node-test' });

test('a database copied from the migrated template', async () => {
  const sql = postgres(db.url, { max: 1, onnotice: () => {} });
  await sql`INSERT INTO notes VALUES (1, 'a')`;
  const [row] = await sql`SELECT count(*)::int AS n FROM notes`;
  assert.equal(row.n, 1);
  await sql.end();
  console.log(`FIXTURE_DB=${db.name}`);
});

test('keys under a fresh prefix', async () => {
  const redis = new Redis(kvs.url, { enableReadyCheck: false, lazyConnect: true });
  await redis.connect();
  await redis.set(`${kvs.prefix}k`, 'v', 'PX', 60_000);
  assert.equal(await redis.get(`${kvs.prefix}k`), 'v');
  redis.disconnect();
  console.log(`FIXTURE_PREFIX=${kvs.prefix}`);
});
