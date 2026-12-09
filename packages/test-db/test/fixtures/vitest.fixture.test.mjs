// Run by the integration test with `vitest run --config vitest.fixture.config.mjs` and the test env.
import { Redis } from 'ioredis';
import postgres from 'postgres';
import { expect, it } from 'vitest';
import { useKeyPrefix, useTestDatabase } from '../../src/vitest.js';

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
const kvs = useKeyPrefix({ namespace: 'vitest' });

it('a database copied from the migrated template', async () => {
  const sql = postgres(db.url, { max: 1, onnotice: () => {} });
  await sql`INSERT INTO notes VALUES (1, 'a')`;
  const [row] = await sql`SELECT count(*)::int AS n FROM notes`;
  expect(row.n).toBe(1);
  await sql.end();
  console.log(`FIXTURE_DB=${db.name}`);
});

it('keys under a fresh prefix', async () => {
  const redis = new Redis(kvs.url, { enableReadyCheck: false, lazyConnect: true });
  await redis.connect();
  await redis.set(`${kvs.prefix}k`, 'v', 'PX', 60_000);
  expect(await redis.get(`${kvs.prefix}k`)).toBe('v');
  redis.disconnect();
  console.log(`FIXTURE_PREFIX=${kvs.prefix}`);
});
