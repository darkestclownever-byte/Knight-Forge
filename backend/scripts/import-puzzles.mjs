import { readFileSync } from 'node:fs';
import { createStore } from '../src/store.mjs';

const inputPath = process.argv[2];
if (!inputPath) {
  console.error('Usage: npm run import-puzzles -- /path/to/puzzles.json');
  process.exit(2);
}

const parsed = JSON.parse(readFileSync(inputPath, 'utf8'));
const puzzles = Array.isArray(parsed) ? parsed : parsed.puzzles;
if (!Array.isArray(puzzles)) {
  throw new TypeError('The import file must contain an array or an object with a puzzles array.');
}

const databasePath = process.env.DATABASE_PATH ?? './data/knight-forge.sqlite';
const store = createStore(databasePath);
try {
  for (const puzzle of puzzles) store.upsertPuzzle(puzzle);
  console.log(`Imported ${puzzles.length} puzzle(s) into ${databasePath}.`);
} finally {
  store.close();
}
