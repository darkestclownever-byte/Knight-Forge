import { createServer } from 'node:http';
import { initializeApp } from 'firebase-admin/app';
import { getAuth } from 'firebase-admin/auth';
import { createApiHandler, HttpError } from './api.mjs';
import { createStore } from './store.mjs';

const host = process.env.HOST ?? '0.0.0.0';
const port = Number(process.env.PORT ?? 8080);
const databasePath = process.env.DATABASE_PATH ?? './data/knight-forge.sqlite';
const projectId = process.env.FIREBASE_PROJECT_ID;

if (!Number.isInteger(port) || port < 1 || port > 65535) {
  throw new Error('PORT must be an integer between 1 and 65535.');
}

let firebaseAuth;
async function verifyFirebaseIdToken(token) {
  if (!projectId) {
    throw new HttpError(503, 'Set FIREBASE_PROJECT_ID before using authenticated endpoints.');
  }
  if (!firebaseAuth) {
    // ID tokens are verified with Firebase's public signing certificates and project ID.
    // A service-account credential is only needed for privileged Admin operations, not verification.
    const app = initializeApp({ projectId }, 'knight-forge-personal-api');
    firebaseAuth = getAuth(app);
  }
  const decodedToken = await firebaseAuth.verifyIdToken(token);
  return { uid: decodedToken.uid };
}

const store = createStore(databasePath);
const server = createServer(
  createApiHandler({
    store,
    verifyIdToken: verifyFirebaseIdToken,
  }),
);

server.listen(port, host, () => {
  console.log(`Knight Forge personal API listening on ${host}:${port}`);
  console.log(`SQLite database: ${databasePath}`);
});

function shutdown(signal) {
  console.log(`${signal} received; shutting down.`);
  server.close(() => {
    store.close();
    process.exit(0);
  });
  server.closeAllConnections();
  setTimeout(() => process.exit(1), 10_000).unref();
}

process.on('SIGINT', () => shutdown('SIGINT'));
process.on('SIGTERM', () => shutdown('SIGTERM'));
