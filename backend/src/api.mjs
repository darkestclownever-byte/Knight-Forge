const apiPrefix = '/api/v1';
const maxRequestBytes = 600 * 1024;
const allowedTournamentStatuses = new Set(['open', 'running', 'finished']);
const allowedStudyVisibilities = new Set(['public', 'unlisted', 'private']);
const movePattern = /^[a-h][1-8][a-h][1-8][qrbn]?$/;

export class HttpError extends Error {
  constructor(status, message) {
    super(message);
    this.status = status;
  }
}

function sendJson(response, status, data) {
  const payload = JSON.stringify(data);
  response.writeHead(status, {
    'content-type': 'application/json; charset=utf-8',
    'cache-control': 'no-store',
    'x-content-type-options': 'nosniff',
    'content-length': Buffer.byteLength(payload),
  });
  response.end(payload);
}

function sendNoContent(response) {
  response.writeHead(204, {
    'cache-control': 'no-store',
    'x-content-type-options': 'nosniff',
  });
  response.end();
}

async function readJsonBody(request) {
  const contentType = request.headers['content-type'] ?? '';
  if (!contentType.toLowerCase().startsWith('application/json')) {
    throw new HttpError(415, 'Send a JSON request body.');
  }

  const chunks = [];
  let totalBytes = 0;
  for await (const chunk of request) {
    totalBytes += chunk.length;
    if (totalBytes > maxRequestBytes) throw new HttpError(413, 'Request body is too large.');
    chunks.push(chunk);
  }
  if (totalBytes === 0) throw new HttpError(400, 'Request body is required.');

  try {
    return JSON.parse(Buffer.concat(chunks).toString('utf8'));
  } catch {
    throw new HttpError(400, 'Request body is not valid JSON.');
  }
}

async function authenticate(request, verifyIdToken, optional = false) {
  const authorization = request.headers.authorization;
  if (!authorization) {
    if (optional) return null;
    throw new HttpError(401, 'Sign in is required.');
  }
  const match = authorization.match(/^Bearer ([^\s]+)$/i);
  if (!match) throw new HttpError(401, 'Use a Firebase ID token as a Bearer token.');
  if (typeof verifyIdToken !== 'function') {
    throw new HttpError(503, 'Firebase token verification is not configured.');
  }

  try {
    const user = await verifyIdToken(match[1]);
    if (!user || typeof user.uid !== 'string' || user.uid.length === 0) {
      throw new Error('Token did not contain a user ID.');
    }
    return user;
  } catch (error) {
    if (error instanceof HttpError) throw error;
    if (error?.status === 503) throw new HttpError(503, 'Firebase token verification is not configured.');
    throw new HttpError(401, 'Firebase ID token is invalid or expired.');
  }
}

function requireObject(value, label = 'Request body') {
  if (!value || typeof value !== 'object' || Array.isArray(value)) {
    throw new HttpError(400, `${label} must be a JSON object.`);
  }
  return value;
}

function requireTitle(value) {
  if (typeof value !== 'string' || value.trim().length < 1 || value.trim().length > 100) {
    throw new HttpError(400, 'Title must contain 1 to 100 characters.');
  }
  return value.trim();
}

function requirePgn(value) {
  if (typeof value !== 'string' || Buffer.byteLength(value, 'utf8') > 500 * 1024) {
    throw new HttpError(400, 'PGN must be a string of at most 500 KB.');
  }
  return value;
}

function validateDate(value) {
  if (typeof value !== 'string' || !/^\d{4}-\d{2}-\d{2}$/.test(value)) return false;
  const date = new Date(`${value}T00:00:00.000Z`);
  return Number.isFinite(date.valueOf()) && date.toISOString().slice(0, 10) === value;
}

function validateTournamentInput(body) {
  requireObject(body, 'Tournament');
  const title = requireTitle(body.title);
  if (title.length > 80) throw new HttpError(400, 'Tournament title cannot exceed 80 characters.');
  const description = body.description ?? '';
  if (typeof description !== 'string' || description.length > 500) {
    throw new HttpError(400, 'Tournament description cannot exceed 500 characters.');
  }
  const startMillis = Date.parse(body.startsAt);
  if (typeof body.startsAt !== 'string' || !Number.isFinite(startMillis)) {
    throw new HttpError(400, 'startsAt must be a valid ISO date and time.');
  }
  const initialSeconds = body.timeControl?.initialSeconds;
  const incrementSeconds = body.timeControl?.incrementSeconds;
  if (
    !Number.isInteger(initialSeconds) ||
    initialSeconds < 30 ||
    initialSeconds > 86400 ||
    !Number.isInteger(incrementSeconds) ||
    incrementSeconds < 0 ||
    incrementSeconds > 60
  ) {
    throw new HttpError(400, 'Time control is invalid.');
  }
  if (!Number.isInteger(body.maxPlayers) || body.maxPlayers < 2 || body.maxPlayers > 512) {
    throw new HttpError(400, 'maxPlayers must be an integer from 2 to 512.');
  }

  return {
    title,
    description: description.trim(),
    startsAt: new Date(startMillis).toISOString(),
    timeControl: { initialSeconds, incrementSeconds },
    maxPlayers: body.maxPlayers,
  };
}

function validateStudyPatch(body) {
  if (!body || typeof body !== 'object' || Array.isArray(body)) {
    throw new HttpError(400, 'Study update must be a JSON object.');
  }
  if (!Number.isInteger(body.revision) || body.revision < 1) {
    throw new HttpError(400, 'A positive study revision is required.');
  }
  const patch = {};
  if ('title' in body) patch.title = requireTitle(body.title);
  if ('visibility' in body) {
    if (!allowedStudyVisibilities.has(body.visibility)) {
      throw new HttpError(400, 'visibility must be public, unlisted, or private.');
    }
    patch.visibility = body.visibility;
  }
  if ('pgn' in body) patch.pgn = requirePgn(body.pgn);
  if (Object.keys(patch).length === 0) throw new HttpError(400, 'No study fields were provided.');
  return { revision: body.revision, patch };
}

function routeId(pathname, pattern) {
  const match = pathname.match(pattern);
  return match ? decodeURIComponent(match[1]) : null;
}

export function createApiHandler({ store, verifyIdToken }) {
  return async function handleApiRequest(request, response) {
    try {
      const requestUrl = new URL(request.url ?? '/', 'http://localhost');
      const pathname = requestUrl.pathname;
      const method = request.method ?? 'GET';

      if (method === 'GET' && pathname === '/healthz') {
        const databaseOk = store.healthCheck();
        return sendJson(response, databaseOk ? 200 : 503, {
          status: databaseOk ? 'ok' : 'degraded',
          database: databaseOk ? 'ok' : 'unavailable',
        });
      }

      if (method === 'GET' && pathname === `${apiPrefix}/puzzles/progress`) {
        const user = await authenticate(request, verifyIdToken);
        return sendJson(response, 200, store.getPuzzleProgress(user.uid));
      }

      if (method === 'GET' && pathname === `${apiPrefix}/puzzles/daily`) {
        const date = requestUrl.searchParams.get('date') ?? new Date().toISOString().slice(0, 10);
        if (!validateDate(date)) throw new HttpError(400, 'date must use YYYY-MM-DD format.');
        const puzzle = store.getDailyPuzzle(date);
        if (!puzzle) throw new HttpError(404, 'No puzzle is configured for that date.');
        return sendJson(response, 200, puzzle);
      }

      if (method === 'GET' && pathname === `${apiPrefix}/puzzles`) {
        const limitValue = Number(requestUrl.searchParams.get('limit') ?? 30);
        if (!Number.isInteger(limitValue) || limitValue < 1 || limitValue > 100) {
          throw new HttpError(400, 'limit must be an integer from 1 to 100.');
        }
        return sendJson(response, 200, { puzzles: store.listPuzzles(limitValue) });
      }

      const puzzleAttemptId = routeId(
        pathname,
        new RegExp(`^${apiPrefix}/puzzles/([^/]+)/attempt$`),
      );
      if (method === 'POST' && puzzleAttemptId !== null) {
        const user = await authenticate(request, verifyIdToken);
        const body = await readJsonBody(request);
        if (
          !Array.isArray(body.moves) ||
          body.moves.length < 1 ||
          body.moves.length > 80 ||
          body.moves.some((move) => typeof move !== 'string' || !movePattern.test(move))
        ) {
          throw new HttpError(400, 'moves must be an array of UCI chess moves.');
        }
        const attempt = store.recordPuzzleAttempt(puzzleAttemptId, user.uid, body.moves);
        if (!attempt) throw new HttpError(404, 'Puzzle not found.');
        return sendJson(response, 200, attempt);
      }

      const puzzleId = routeId(pathname, new RegExp(`^${apiPrefix}/puzzles/([^/]+)$`));
      if (method === 'GET' && puzzleId !== null) {
        const puzzle = store.getPuzzleById(puzzleId);
        if (!puzzle) throw new HttpError(404, 'Puzzle not found.');
        return sendJson(response, 200, puzzle);
      }

      if (method === 'GET' && pathname === `${apiPrefix}/tournaments`) {
        const status = requestUrl.searchParams.get('status');
        if (status !== null && !allowedTournamentStatuses.has(status)) {
          throw new HttpError(400, 'status must be open, running, or finished.');
        }
        return sendJson(response, 200, { tournaments: store.listTournaments(status) });
      }

      if (method === 'POST' && pathname === `${apiPrefix}/tournaments`) {
        const user = await authenticate(request, verifyIdToken);
        const body = await readJsonBody(request);
        const input = validateTournamentInput(body);
        const tournament = store.createTournament({ ...input, ownerUid: user.uid });
        return sendJson(response, 201, tournament);
      }

      const tournamentJoinId = routeId(
        pathname,
        new RegExp(`^${apiPrefix}/tournaments/([^/]+)/join$`),
      );
      if (method === 'POST' && tournamentJoinId !== null) {
        const user = await authenticate(request, verifyIdToken);
        const result = store.joinTournament(tournamentJoinId, user.uid);
        if (result.kind === 'not_found') throw new HttpError(404, 'Tournament not found.');
        if (result.kind === 'closed') throw new HttpError(409, 'Tournament registration is closed.');
        if (result.kind === 'full') throw new HttpError(409, 'Tournament is full.');
        return sendJson(response, result.kind === 'already_joined' ? 200 : 201, {
          alreadyJoined: result.kind === 'already_joined',
          tournament: result.tournament,
        });
      }

      const tournamentId = routeId(
        pathname,
        new RegExp(`^${apiPrefix}/tournaments/([^/]+)$`),
      );
      if (method === 'GET' && tournamentId !== null) {
        const tournament = store.getTournament(tournamentId);
        if (!tournament) throw new HttpError(404, 'Tournament not found.');
        return sendJson(response, 200, tournament);
      }

      if (method === 'GET' && pathname === `${apiPrefix}/studies`) {
        const user = await authenticate(request, verifyIdToken, true);
        return sendJson(response, 200, { studies: store.listStudies(user?.uid ?? null) });
      }

      if (method === 'POST' && pathname === `${apiPrefix}/studies`) {
        const user = await authenticate(request, verifyIdToken);
        const body = await readJsonBody(request);
        const title = requireTitle(body.title);
        const pgn = requirePgn(body.pgn);
        const visibility = body.visibility ?? 'private';
        if (!allowedStudyVisibilities.has(visibility)) {
          throw new HttpError(400, 'visibility must be public, unlisted, or private.');
        }
        const study = store.createStudy({ ownerUid: user.uid, title, pgn, visibility });
        return sendJson(response, 201, study);
      }

      const studyId = routeId(pathname, new RegExp(`^${apiPrefix}/studies/([^/]+)$`));
      if (studyId !== null && method === 'GET') {
        const user = await authenticate(request, verifyIdToken, true);
        const study = store.getStudy(studyId);
        if (!study || (study.visibility === 'private' && study.ownerUid !== user?.uid)) {
          throw new HttpError(404, 'Study not found.');
        }
        return sendJson(response, 200, study);
      }

      if (studyId !== null && method === 'PATCH') {
        const user = await authenticate(request, verifyIdToken);
        const body = await readJsonBody(request);
        const { revision, patch } = validateStudyPatch(body);
        const result = store.updateStudy(studyId, user.uid, revision, patch);
        if (result.kind === 'not_found') throw new HttpError(404, 'Study not found.');
        if (result.kind === 'conflict') {
          throw new HttpError(409, 'Study changed since it was loaded; refresh before saving.');
        }
        return sendJson(response, 200, result.study);
      }

      if (studyId !== null && method === 'DELETE') {
        const user = await authenticate(request, verifyIdToken);
        if (!store.deleteStudy(studyId, user.uid)) throw new HttpError(404, 'Study not found.');
        return sendNoContent(response);
      }

      throw new HttpError(404, 'Route not found.');
    } catch (error) {
      if (response.headersSent) {
        response.destroy();
        return;
      }
      const status = error instanceof HttpError ? error.status : 500;
      if (status === 500) console.error('Unhandled API error:', error);
      const message = status === 500 ? 'Internal server error.' : error.message;
      return sendJson(response, status, { error: message });
    }
  };
}
