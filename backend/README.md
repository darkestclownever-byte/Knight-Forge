# Knight Forge personal API (first backend milestone)

This small Node.js service is the starting point for the features assigned to the personal server:

- **3 — Puzzles:** public puzzle delivery, authenticated attempts/progress, and a local JSON import
  command. Puzzle solutions are never returned by read endpoints.
- **6 — Tournaments:** create an event, list/view it, and register players with capacity checks.
- **7 — Studies:** create, list, read, update, and delete PGN studies with owner checks and revision
  conflict detection.

The service uses Node 24.12+, SQLite, and Firebase Admin token verification. SQLite keeps the personal
server light; mount/persist the directory containing the database and back it up. Firebase Admin
is used only to verify Firebase Authentication ID tokens. The mobile app must send its Firebase ID
token in `Authorization: Bearer <token>` for protected endpoints.

## Local run

```sh
cd backend
npm ci
cp .env.example .env
# Set FIREBASE_PROJECT_ID to your own Firebase project.
npm start
```

For local Auth Emulator testing, set `FIREBASE_AUTH_EMULATOR_HOST` and `FIREBASE_PROJECT_ID`.
If this API later sends FCM notifications or calls privileged Firebase Admin APIs, provision a
least-privilege service account on the server through its secret manager; do not put its private
key in the Flutter app, a committed `.env`, or chat.

The default API binds to `0.0.0.0:8080`. Put HTTPS/TLS in front of it with a reverse proxy (for
example Caddy or Nginx) before exposing it publicly. The database defaults to
`backend/data/knight-forge.sqlite`; that directory is ignored by Git.

## Manual VPS deployment

`.github/workflows/deploy_personal_api.yml` deploys the exact commit selected in GitHub Actions to
an Ubuntu/Debian server over SSH. It uses repository secrets `FIREBASE_PROJECT_ID`,
`KNIGHTFORGE_API_BASE_URL`, `SERVER_HOST`, `SERVER_PORT`, `SERVER_USER`, and
`SERVER_SSH_PRIVATE_KEY`. It also requires `SERVER_SSH_KNOWN_HOSTS` as a repository secret or
variable: add the server's verified `known_hosts` entry. The workflow refuses to disable SSH
host-key checking. Use an unencrypted, dedicated deploy key for `SERVER_SSH_PRIVATE_KEY`.

The SSH user must have passwordless sudo for the installer. The workflow installs Node 24, the API
as a systemd service, Nginx, and Certbot; `KNIGHTFORGE_API_BASE_URL` must be an HTTPS DNS origin
pointing to the VPS, and inbound ports 80/443 must reach it for certificate issuance. It does not
need a Firebase service-account key for ID-token verification. It does not configure DNS or a
cloud-provider firewall. Run the workflow only after the deployment workflow is available on the
default branch, then select the commit/branch you intend to deploy.

## Endpoints in this milestone

| Method and path | Purpose | Auth |
|---|---|---|
| `GET /healthz` | Liveness/database check | No |
| `GET /api/v1/puzzles` | List puzzle metadata | No |
| `GET /api/v1/puzzles/daily?date=YYYY-MM-DD` | Get a daily puzzle, without its answer | No |
| `GET /api/v1/puzzles/:id` | Get puzzle data, without its answer | No |
| `POST /api/v1/puzzles/:id/attempt` | Check a submitted UCI move line | Firebase user |
| `GET /api/v1/puzzles/progress` | Read the signed-in user's puzzle totals | Firebase user |
| `GET /api/v1/tournaments?status=open` | List tournament events | No |
| `GET /api/v1/tournaments/:id` | View an event | No |
| `POST /api/v1/tournaments` | Create an event | Firebase user |
| `POST /api/v1/tournaments/:id/join` | Register for an open event | Firebase user |
| `GET /api/v1/studies` | List public and/or own studies | Optional |
| `GET /api/v1/studies/:id` | Read a study | Private studies require owner |
| `POST /api/v1/studies` | Create a study (private by default) | Firebase user |
| `PATCH /api/v1/studies/:id` | Update with expected `revision` | Owner |
| `DELETE /api/v1/studies/:id` | Delete a study | Owner |

Puzzle import files are JSON arrays (or `{ "puzzles": [...] }`) using this shape:

```json
{
  "id": "your-puzzle-id",
  "dailyDate": "2030-01-02",
  "fen": "FEN supplied by your puzzle source",
  "rating": 1200,
  "themes": ["mateIn1"],
  "solutions": [["e2e4", "e7e5"]]
}
```

Use `null` for `dailyDate` when the puzzle is not the daily one. Import only a puzzle collection you
have the rights to use; this repository does not include or fetch a Lichess puzzle dataset.

```sh
DATABASE_PATH=./data/knight-forge.sqlite npm run import-puzzles -- /path/to/your-puzzles.json
npm test
```

## Important scope boundary

This is a **first backend milestone**, not the complete online chess service. Tournament creation
and registration are implemented, but pairings, rounds, standings, and connecting participants to
live games still need the Firebase game service. Studies currently store a PGN document; shared
live editing and chapters are future work. The mobile client has not yet been switched from its
current Lichess API contracts to these endpoints.

The selected Firebase-side features (live/correspondence games, accounts, friends/community, and
push notifications) also need their own Firebase Auth/Firestore rules and trusted game/notification
logic. Firestore is data storage, not a substitute for those server-side checks. The app's current
Firebase files point to the upstream Lichess project; do not use them for Knight Forge. Replace
those with your own Firebase project configuration before enabling Firebase features.
