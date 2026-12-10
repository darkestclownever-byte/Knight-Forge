# Puzzle catalog

`puzzles.tsv` is a fixed 3,000-puzzle subset of the Lichess public puzzle database, CC0 1.0. The source snapshot is dated 2026-12-07 and was filtered to 230 puzzles in each 200-point rating band from 400–599 through 2600–2799, plus 240 puzzles rated 2800–2999. Puzzle IDs, FENs, ratings, and UCI solution lines are data; no Lichess application code is included.

Each non-comment row is `id|rating|fen|uci-solution`. The FEN is the starting position; the first UCI move is the player's solution move. Opponent replies and later solver moves alternate in the solution field. The server imports the catalog into SQLite on its first start and serves only the current position and one response move at a time, so the answer line is not sent to the app.

Source: [Lichess puzzle database](https://database.lichess.org/#puzzles), CC0 1.0. A representative derived mirror used during selection is `fakhrulnugroho/chess-puzzle` (README records the 2026-12-07 source snapshot and CC0 provenance). The chosen positions and move sequences were checked for legal UCI moves before inclusion.
