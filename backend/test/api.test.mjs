import assert from 'node:assert/strict';
import { createServer } from 'node:http';
import { after, before, test } from 'node:test';
import { createApiHandler } from '../src/api.mjs';
import { createStore } from '../src/store.mjs';

const servers = new Set();

async function withApi(callback) {
  const store = createStore(':memory:');
  const server = createServer(
    createApiHandler({
      store,
      verifyIdToken: async (token) => ({ uid: token }),
    }),
  );
  servers.add({ server, store });
  await new Promise((resolve, reject) => {
    server.once('error', reject);
    server.listen(0, '127.0.0.1', resolve);
  });
  const address = server.address();
  await callback(`http://127.0.0.1:${address.port}`, store);
}

after(async () => {
  await Promise.all(
    [...servers].map(
      ({ server, store }) =>
        new Promise((resolve) => {
          server.close(() => {
            store.close();
            resolve();
          });
          server.closeAllConnections();
        }),
    ),
  );
});

function authHeaders(uid, extra = {}) {
  return { authorization: `Bearer ${uid}`, ...extra };
}

async function readJson(response) {
  return response.json();
}

test('health check works and puzzle responses do not disclose solutions', async () => {
  await withApi(async (baseUrl, store) => {
    store.upsertPuzzle({
      id: 'daily-1',
      dailyDate: '2030-01-02',
      fen: 'startpos',
      rating: 1200,
      themes: ['tactics'],
      solutions: [['e2e4', 'e7e5']],
    });

    const health = await fetch(`${baseUrl}/healthz`);
    assert.equal(health.status, 200);
    assert.deepEqual(await readJson(health), { status: 'ok', database: 'ok' });

    const puzzle = await fetch(`${baseUrl}/api/v1/puzzles/daily?date=2030-01-02`);
    assert.equal(puzzle.status, 200);
    const puzzleData = await readJson(puzzle);
    assert.equal(puzzleData.id, 'daily-1');
    assert.equal(puzzleData.fen, 'startpos');
    assert.equal('solutions' in puzzleData, false);
  });
});

test('puzzle attempts require Firebase auth and only return solution progress', async () => {
  await withApi(async (baseUrl, store) => {
    store.upsertPuzzle({
      id: 'puzzle-2',
      dailyDate: null,
      fen: 'startpos',
      rating: 1500,
      themes: ['fork'],
      solutions: [['e2e4', 'e7e5']],
    });

    const unauthorized = await fetch(`${baseUrl}/api/v1/puzzles/puzzle-2/attempt`, {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify({ moves: ['e2e4'] }),
    });
    assert.equal(unauthorized.status, 401);

    const partial = await fetch(`${baseUrl}/api/v1/puzzles/puzzle-2/attempt`, {
      method: 'POST',
      headers: authHeaders('alice', { 'content-type': 'application/json' }),
      body: JSON.stringify({ moves: ['e2e4'] }),
    });
    assert.equal(partial.status, 200);
    const partialResult = await readJson(partial);
    assert.equal(partialResult.correct, true);
    assert.equal(partialResult.solved, false);
    assert.equal(typeof partialResult.attemptId, 'string');

    const complete = await fetch(`${baseUrl}/api/v1/puzzles/puzzle-2/attempt`, {
      method: 'POST',
      headers: authHeaders('alice', { 'content-type': 'application/json' }),
      body: JSON.stringify({ moves: ['e2e4', 'e7e5'] }),
    });
    assert.equal(complete.status, 200);
    assert.equal((await readJson(complete)).solved, true);

    const progress = await fetch(`${baseUrl}/api/v1/puzzles/progress`, {
      headers: authHeaders('alice'),
    });
    assert.deepEqual(await readJson(progress), {
      attempts: 2,
      correctAttempts: 2,
      solvedPuzzles: 1,
    });
  });
});

test('tournament registration is authenticated and respects capacity', async () => {
  await withApi(async (baseUrl) => {
    const created = await fetch(`${baseUrl}/api/v1/tournaments`, {
      method: 'POST',
      headers: authHeaders('organizer', { 'content-type': 'application/json' }),
      body: JSON.stringify({
        title: 'Knight Forge test event',
        description: 'A small test event.',
        startsAt: '2030-01-02T12:00:00.000Z',
        timeControl: { initialSeconds: 300, incrementSeconds: 3 },
        maxPlayers: 2,
      }),
    });
    assert.equal(created.status, 201);
    const tournament = await readJson(created);

    const first = await fetch(`${baseUrl}/api/v1/tournaments/${tournament.id}/join`, {
      method: 'POST',
      headers: authHeaders('alice'),
    });
    assert.equal(first.status, 201);
    assert.equal((await readJson(first)).tournament.playerCount, 1);

    const second = await fetch(`${baseUrl}/api/v1/tournaments/${tournament.id}/join`, {
      method: 'POST',
      headers: authHeaders('bob'),
    });
    assert.equal(second.status, 201);

    const third = await fetch(`${baseUrl}/api/v1/tournaments/${tournament.id}/join`, {
      method: 'POST',
      headers: authHeaders('carol'),
    });
    assert.equal(third.status, 409);
  });
});

test('private studies are owner-only and updates use revisions', async () => {
  await withApi(async (baseUrl) => {
    const created = await fetch(`${baseUrl}/api/v1/studies`, {
      method: 'POST',
      headers: authHeaders('alice', { 'content-type': 'application/json' }),
      body: JSON.stringify({ title: 'My opening notes', pgn: '[Event "Local"]\n*' }),
    });
    assert.equal(created.status, 201);
    const study = await readJson(created);
    assert.equal(study.visibility, 'private');

    const hidden = await fetch(`${baseUrl}/api/v1/studies/${study.id}`, {
      headers: authHeaders('bob'),
    });
    assert.equal(hidden.status, 404);

    const update = await fetch(`${baseUrl}/api/v1/studies/${study.id}`, {
      method: 'PATCH',
      headers: authHeaders('alice', { 'content-type': 'application/json' }),
      body: JSON.stringify({ revision: 1, title: 'Updated opening notes' }),
    });
    assert.equal(update.status, 200);
    assert.equal((await readJson(update)).revision, 2);

    const staleUpdate = await fetch(`${baseUrl}/api/v1/studies/${study.id}`, {
      method: 'PATCH',
      headers: authHeaders('alice', { 'content-type': 'application/json' }),
      body: JSON.stringify({ revision: 1, title: 'Stale write' }),
    });
    assert.equal(staleUpdate.status, 409);
  });
});
