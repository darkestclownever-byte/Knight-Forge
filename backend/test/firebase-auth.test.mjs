import assert from 'node:assert/strict';
import test from 'node:test';
import { deleteApp, initializeApp } from 'firebase-admin/app';
import { getAuth } from 'firebase-admin/auth';

test('Firebase ID token verification initializes from project ID without ADC', async () => {
  const app = initializeApp({ projectId: 'knight-forge' }, 'firebase-auth-project-id-test');
  try {
    await assert.rejects(getAuth(app).verifyIdToken('not-a-jwt'), (error) => {
      assert.equal(error.code, 'auth/argument-error');
      return true;
    });
  } finally {
    await deleteApp(app);
  }
});
