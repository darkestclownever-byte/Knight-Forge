import { mkdirSync } from 'node:fs';
import { dirname, resolve } from 'node:path';
import { randomUUID } from 'node:crypto';
import Database from 'better-sqlite3';

const allowedStudyVisibilities = new Set(['public', 'unlisted', 'private']);
const movePattern = /^[a-h][1-8][a-h][1-8][qrbn]?$/;

function parseJson(value) {
  return JSON.parse(value);
}

function puzzleFromRow(row) {
  if (!row) return null;
  return {
    id: row.id,
    dailyDate: row.daily_date,
    fen: row.fen,
    rating: row.rating,
    themes: parseJson(row.themes_json),
    createdAt: row.created_at,
  };
}

function tournamentFromRow(row) {
  if (!row) return null;
  return {
    id: row.id,
    ownerUid: row.owner_uid,
    title: row.title,
    description: row.description,
    startsAt: row.starts_at,
    timeControl: parseJson(row.time_control_json),
    maxPlayers: row.max_players,
    playerCount: row.player_count,
    status: row.status,
    createdAt: row.created_at,
  };
}

function studyFromRow(row, includePgn = false) {
  if (!row) return null;
  return {
    id: row.id,
    ownerUid: row.owner_uid,
    title: row.title,
    visibility: row.visibility,
    revision: row.revision,
    createdAt: row.created_at,
    updatedAt: row.updated_at,
    ...(includePgn ? { pgn: row.pgn } : {}),
  };
}

function validatePuzzle(puzzle) {
  if (!puzzle || typeof puzzle !== 'object') throw new TypeError('Puzzle must be an object.');
  if (typeof puzzle.id !== 'string' || !/^[A-Za-z0-9_-]{1,64}$/.test(puzzle.id)) {
    throw new TypeError('Puzzle id must contain 1 to 64 letters, numbers, underscores, or hyphens.');
  }
  if (typeof puzzle.fen !== 'string' || puzzle.fen.trim().length === 0 || puzzle.fen.length > 200) {
    throw new TypeError('Puzzle FEN must contain 1 to 200 characters.');
  }
  if (!Number.isInteger(puzzle.rating) || puzzle.rating < 0 || puzzle.rating > 4000) {
    throw new TypeError('Puzzle rating must be an integer from 0 to 4000.');
  }
  if (
    puzzle.dailyDate !== null &&
    puzzle.dailyDate !== undefined &&
    (typeof puzzle.dailyDate !== 'string' || !/^\d{4}-\d{2}-\d{2}$/.test(puzzle.dailyDate))
  ) {
    throw new TypeError('Puzzle dailyDate must be null or a YYYY-MM-DD date.');
  }
  if (
    !Array.isArray(puzzle.themes) ||
    puzzle.themes.length > 20 ||
    puzzle.themes.some((theme) => typeof theme !== 'string' || theme.length > 40)
  ) {
    throw new TypeError('Puzzle themes must be an array of up to 20 short strings.');
  }
  if (
    !Array.isArray(puzzle.solutions) ||
    puzzle.solutions.length === 0 ||
    puzzle.solutions.length > 10 ||
    puzzle.solutions.some(
      (line) =>
        !Array.isArray(line) ||
        line.length === 0 ||
        line.length > 80 ||
        line.some((move) => typeof move !== 'string' || !movePattern.test(move)),
    )
  ) {
    throw new TypeError('Puzzle solutions must contain one to ten UCI move lines.');
  }
}

function validateStudyVisibility(visibility) {
  return allowedStudyVisibilities.has(visibility);
}

export function createStore(filename) {
  if (filename !== ':memory:') {
    mkdirSync(dirname(resolve(filename)), { recursive: true });
  }

  const database = new Database(filename);
  database.pragma('foreign_keys = ON');
  database.pragma('journal_mode = WAL');
  database.pragma('busy_timeout = 5000');
  database.exec(`
    CREATE TABLE IF NOT EXISTS puzzles (
      id TEXT PRIMARY KEY,
      daily_date TEXT UNIQUE,
      fen TEXT NOT NULL,
      rating INTEGER NOT NULL,
      themes_json TEXT NOT NULL,
      solutions_json TEXT NOT NULL,
      created_at TEXT NOT NULL
    );

    CREATE TABLE IF NOT EXISTS puzzle_attempts (
      id TEXT PRIMARY KEY,
      puzzle_id TEXT NOT NULL REFERENCES puzzles(id) ON DELETE CASCADE,
      user_uid TEXT NOT NULL,
      moves_json TEXT NOT NULL,
      correct INTEGER NOT NULL CHECK (correct IN (0, 1)),
      solved INTEGER NOT NULL CHECK (solved IN (0, 1)),
      attempted_at TEXT NOT NULL
    );
    CREATE INDEX IF NOT EXISTS puzzle_attempts_by_user
      ON puzzle_attempts(user_uid, attempted_at DESC);

    CREATE TABLE IF NOT EXISTS tournaments (
      id TEXT PRIMARY KEY,
      owner_uid TEXT NOT NULL,
      title TEXT NOT NULL,
      description TEXT NOT NULL,
      starts_at TEXT NOT NULL,
      time_control_json TEXT NOT NULL,
      max_players INTEGER NOT NULL,
      status TEXT NOT NULL CHECK (status IN ('open', 'running', 'finished')),
      created_at TEXT NOT NULL
    );
    CREATE INDEX IF NOT EXISTS tournaments_by_status_date
      ON tournaments(status, starts_at);

    CREATE TABLE IF NOT EXISTS tournament_players (
      tournament_id TEXT NOT NULL REFERENCES tournaments(id) ON DELETE CASCADE,
      user_uid TEXT NOT NULL,
      joined_at TEXT NOT NULL,
      PRIMARY KEY (tournament_id, user_uid)
    );

    CREATE TABLE IF NOT EXISTS studies (
      id TEXT PRIMARY KEY,
      owner_uid TEXT NOT NULL,
      title TEXT NOT NULL,
      visibility TEXT NOT NULL CHECK (visibility IN ('public', 'unlisted', 'private')),
      pgn TEXT NOT NULL,
      revision INTEGER NOT NULL DEFAULT 1,
      created_at TEXT NOT NULL,
      updated_at TEXT NOT NULL
    );
    CREATE INDEX IF NOT EXISTS studies_by_owner
      ON studies(owner_uid, updated_at DESC);
    CREATE INDEX IF NOT EXISTS public_studies_by_update
      ON studies(visibility, updated_at DESC);
  `);

  const selectTournament = database.prepare(`
    SELECT t.*, COUNT(p.user_uid) AS player_count
    FROM tournaments t
    LEFT JOIN tournament_players p ON p.tournament_id = t.id
    WHERE t.id = ?
    GROUP BY t.id
  `);
  const selectStudy = database.prepare('SELECT * FROM studies WHERE id = ?');

  const joinTournamentTransaction = database.transaction((tournamentId, userUid, joinedAt) => {
    const tournament = database
      .prepare('SELECT status, max_players FROM tournaments WHERE id = ?')
      .get(tournamentId);
    if (!tournament) return { kind: 'not_found' };
    if (tournament.status !== 'open') return { kind: 'closed' };

    const existing = database
      .prepare('SELECT 1 FROM tournament_players WHERE tournament_id = ? AND user_uid = ?')
      .get(tournamentId, userUid);
    if (existing) return { kind: 'already_joined' };

    const playerCount = database
      .prepare('SELECT COUNT(*) AS count FROM tournament_players WHERE tournament_id = ?')
      .get(tournamentId).count;
    if (playerCount >= tournament.max_players) return { kind: 'full' };

    database
      .prepare(
        'INSERT INTO tournament_players (tournament_id, user_uid, joined_at) VALUES (?, ?, ?)',
      )
      .run(tournamentId, userUid, joinedAt);
    return { kind: 'joined' };
  });

  const updateStudyTransaction = database.transaction(
    (studyId, userUid, expectedRevision, patch, updatedAt) => {
      const existing = selectStudy.get(studyId);
      if (!existing || existing.owner_uid !== userUid) return { kind: 'not_found' };
      if (existing.revision !== expectedRevision) return { kind: 'conflict' };

      const title = patch.title ?? existing.title;
      const visibility = patch.visibility ?? existing.visibility;
      const pgn = patch.pgn ?? existing.pgn;
      if (!validateStudyVisibility(visibility)) return { kind: 'invalid_visibility' };

      const result = database
        .prepare(`
          UPDATE studies
          SET title = ?, visibility = ?, pgn = ?, revision = revision + 1, updated_at = ?
          WHERE id = ? AND owner_uid = ? AND revision = ?
        `)
        .run(title, visibility, pgn, updatedAt, studyId, userUid, expectedRevision);
      if (result.changes !== 1) return { kind: 'conflict' };
      return { kind: 'updated', study: studyFromRow(selectStudy.get(studyId), true) };
    },
  );

  return {
    close() {
      database.close();
    },

    healthCheck() {
      return database.prepare('SELECT 1 AS ok').get().ok === 1;
    },

    upsertPuzzle(puzzle) {
      validatePuzzle(puzzle);
      const createdAt = new Date().toISOString();
      database
        .prepare(`
          INSERT INTO puzzles (id, daily_date, fen, rating, themes_json, solutions_json, created_at)
          VALUES (?, ?, ?, ?, ?, ?, ?)
          ON CONFLICT(id) DO UPDATE SET
            daily_date = excluded.daily_date,
            fen = excluded.fen,
            rating = excluded.rating,
            themes_json = excluded.themes_json,
            solutions_json = excluded.solutions_json
        `)
        .run(
          puzzle.id,
          puzzle.dailyDate ?? null,
          puzzle.fen.trim(),
          puzzle.rating,
          JSON.stringify(puzzle.themes),
          JSON.stringify(puzzle.solutions),
          createdAt,
        );
      return puzzleFromRow(database.prepare('SELECT * FROM puzzles WHERE id = ?').get(puzzle.id));
    },

    listPuzzles(limit = 30) {
      return database
        .prepare('SELECT * FROM puzzles ORDER BY daily_date DESC, created_at DESC LIMIT ?')
        .all(limit)
        .map(puzzleFromRow);
    },

    getPuzzleById(puzzleId) {
      return puzzleFromRow(database.prepare('SELECT * FROM puzzles WHERE id = ?').get(puzzleId));
    },

    getDailyPuzzle(date) {
      return puzzleFromRow(database.prepare('SELECT * FROM puzzles WHERE daily_date = ?').get(date));
    },

    recordPuzzleAttempt(puzzleId, userUid, moves) {
      const row = database.prepare('SELECT solutions_json FROM puzzles WHERE id = ?').get(puzzleId);
      if (!row) return null;
      const solutions = parseJson(row.solutions_json);
      const correct = solutions.some(
        (line) => moves.length <= line.length && moves.every((move, index) => line[index] === move),
      );
      const solved = correct && solutions.some(
        (line) => line.length === moves.length && line.every((move, index) => move === moves[index]),
      );
      const attemptId = randomUUID();
      database
        .prepare(`
          INSERT INTO puzzle_attempts
            (id, puzzle_id, user_uid, moves_json, correct, solved, attempted_at)
          VALUES (?, ?, ?, ?, ?, ?, ?)
        `)
        .run(
          attemptId,
          puzzleId,
          userUid,
          JSON.stringify(moves),
          correct ? 1 : 0,
          solved ? 1 : 0,
          new Date().toISOString(),
        );
      return { attemptId, correct, solved };
    },

    getPuzzleProgress(userUid) {
      const result = database
        .prepare(`
          SELECT
            COUNT(*) AS attempts,
            COALESCE(SUM(correct), 0) AS correctAttempts,
            COUNT(DISTINCT CASE WHEN solved = 1 THEN puzzle_id END) AS solvedPuzzles
          FROM puzzle_attempts
          WHERE user_uid = ?
        `)
        .get(userUid);
      return {
        attempts: result.attempts,
        correctAttempts: result.correctAttempts,
        solvedPuzzles: result.solvedPuzzles,
      };
    },

    createTournament(input) {
      const id = randomUUID();
      const createdAt = new Date().toISOString();
      database
        .prepare(`
          INSERT INTO tournaments
            (id, owner_uid, title, description, starts_at, time_control_json,
             max_players, status, created_at)
          VALUES (?, ?, ?, ?, ?, ?, ?, 'open', ?)
        `)
        .run(
          id,
          input.ownerUid,
          input.title,
          input.description,
          input.startsAt,
          JSON.stringify(input.timeControl),
          input.maxPlayers,
          createdAt,
        );
      return tournamentFromRow(selectTournament.get(id));
    },

    listTournaments(status = null) {
      const query = `
        SELECT t.*, COUNT(p.user_uid) AS player_count
        FROM tournaments t
        LEFT JOIN tournament_players p ON p.tournament_id = t.id
        ${status ? 'WHERE t.status = ?' : ''}
        GROUP BY t.id
        ORDER BY t.starts_at ASC
        LIMIT 100
      `;
      const rows = status
        ? database.prepare(query).all(status)
        : database.prepare(query).all();
      return rows.map(tournamentFromRow);
    },

    getTournament(tournamentId) {
      return tournamentFromRow(selectTournament.get(tournamentId));
    },

    joinTournament(tournamentId, userUid) {
      const result = joinTournamentTransaction(tournamentId, userUid, new Date().toISOString());
      if (result.kind === 'joined' || result.kind === 'already_joined') {
        return { ...result, tournament: tournamentFromRow(selectTournament.get(tournamentId)) };
      }
      return result;
    },

    createStudy(input) {
      const id = randomUUID();
      const now = new Date().toISOString();
      database
        .prepare(`
          INSERT INTO studies
            (id, owner_uid, title, visibility, pgn, revision, created_at, updated_at)
          VALUES (?, ?, ?, ?, ?, 1, ?, ?)
        `)
        .run(id, input.ownerUid, input.title, input.visibility, input.pgn, now, now);
      return studyFromRow(selectStudy.get(id), true);
    },

    listStudies(userUid = null) {
      const rows = userUid
        ? database
            .prepare(`
              SELECT * FROM studies
              WHERE visibility = 'public' OR owner_uid = ?
              ORDER BY updated_at DESC
              LIMIT 100
            `)
            .all(userUid)
        : database
            .prepare(`
              SELECT * FROM studies
              WHERE visibility = 'public'
              ORDER BY updated_at DESC
              LIMIT 100
            `)
            .all();
      return rows.map((row) => studyFromRow(row));
    },

    getStudy(studyId) {
      return studyFromRow(selectStudy.get(studyId), true);
    },

    updateStudy(studyId, userUid, expectedRevision, patch) {
      return updateStudyTransaction(
        studyId,
        userUid,
        expectedRevision,
        patch,
        new Date().toISOString(),
      );
    },

    deleteStudy(studyId, userUid) {
      const result = database
        .prepare('DELETE FROM studies WHERE id = ? AND owner_uid = ?')
        .run(studyId, userUid);
      return result.changes === 1;
    },
  };
}
