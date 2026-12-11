# Knight Forge — online 3D chess

Android chess client and a self-hostable multiplayer service. The **rules engine, 3D renderer and authoritative match server are C**. A small Java bridge uses Android's built-in `HttpsURLConnection` for certificate-validated HTTPS; game rules are not implemented in Java.

**Android application ID:** `com.ultrahacker.knightforge`

## Online play

- **Quick Match:** put players into a public waiting queue and pair them automatically.
- **Private room:** create a room and share its 8-character code; the other player joins by code.
- The C server owns each position, turn and sequence number. It rejects illegal moves, wrong-turn requests and stale state updates.
- In-match voice is opponent-only audio over encrypted WebRTC. The mic starts muted and needs a tap plus Android permission to unmute; the C server only relays authenticated signaling, never audio.
- Online rooms and games are held in server memory, so a server restart clears active matches. Separate password-based accounts are used for daily puzzle quota and progress; they are persisted in SQLite and do not provide multiplayer ratings.

For coturn installation, cloud/VM firewall ports, and backend environment variables, see [server/VOICE_SETUP.md](server/VOICE_SETUP.md).

## Local bots and daily puzzles

- **Stockfish 19 bots** run on-device using official UCI strength settings from 1320 through 3190 Elo. The strongest option (3190) is listed first. These are Stockfish's approximate `UCI_Elo` controls, not measured player ratings; search speed depends on the Android device.
- **3,000 curated puzzles** use a CC0 Lichess-derived catalog. Sign in with Google or a Knight Forge username/password to get three free successful solves per UTC day; the quota resets at the next UTC midnight. Puzzle progress and quota are tracked by the C server in SQLite, not trusted to the client.
- Google login uses Firebase Authentication. Enable the Google provider in Firebase Console → Authentication → Sign-in method, and register the Android app's SHA-1/SHA-256 signing fingerprints there. The C server verifies Firebase ID tokens with Google's Identity Toolkit before creating a server session and linking the Firebase UID to puzzle progress; the existing password-account flow remains supported.
- Configure `FIREBASE_WEB_API_KEY` in the C server's runtime environment using `current_key` from the matching client in `app/google-services.json`. This is a public Firebase client key, not a service-account secret; restrict it to the Identity Toolkit API. For a local shell, extract it without copying the value into source code:

  ```sh
  export FIREBASE_WEB_API_KEY="$(python3 -c 'import json; clients=json.load(open("app/google-services.json"))["client"]; print(next(client["api_key"][0]["current_key"] for client in clients if client["client_info"]["android_client_info"]["package_name"] == "com.ultrahacker.knightforge"))')"
  ```

- Configure `CHESS_DB_PATH` and `CHESS_PUZZLE_FILE` to override the server's default database/catalog paths. Docker persists account and puzzle data under `/var/lib/knightforge`.

## Run the C backend

The C service listens on `127.0.0.1:8080` by default and deliberately has **no built-in TLS**. Put a TLS reverse proxy in front of it; the Android client accepts HTTPS only.

### Build and run directly

```sh
make -C server
./server/chess_server
```

Optional environment variables: `CHESS_BIND` (default `127.0.0.1`), `CHESS_PORT` (default `8080`), `CHESS_DB_PATH` (SQLite account/progress database), `CHESS_PUZZLE_FILE` (puzzle catalog), and `FIREBASE_WEB_API_KEY` (Firebase Google-login verification). The server links OpenSSL `libcrypto`, SQLite and libcurl; on Debian/Ubuntu install `libssl-dev`, `libsqlite3-dev` and `libcurl4-openssl-dev` before building. To enable voice, configure `CHESS_STUN_URI`, `CHESS_TURN_URIS`, and a private `CHESS_TURN_SECRET` as described in [server/VOICE_SETUP.md](server/VOICE_SETUP.md). Chess continues to work when coturn is not configured. Keep the plain HTTP listener private. Do not set `CHESS_BIND=0.0.0.0` on an internet-facing host without an HTTPS proxy and firewall rules.

### Docker + Caddy example

The Docker image binds inside its container on port 8080. Publish it only to the host loopback interface, then use Caddy to terminate TLS:

```sh
docker build -f server/Dockerfile -t knightforge-server .
docker run -d --restart unless-stopped --name knightforge-server \
  -p 127.0.0.1:8080:8080 \
  -v knightforge-data:/var/lib/knightforge knightforge-server
```

Point your domain's DNS to the host, allow inbound ports 80/443 for Caddy's certificate setup, and adapt `server/Caddyfile.example`:

```caddy
chess.your-domain.com {
    encode zstd gzip
    reverse_proxy 127.0.0.1:8080
}
```

After deploying, open the Android app, tap **SERVER SETTINGS**, and enter `https://chess.your-domain.com`. The URL is stored in app-private preferences; no rebuild is needed. One player taps **CREATE** or **QUICK**, and the other uses **JOIN** with the room code (or **QUICK** to join the public queue).

The service exposes `/health`, the chess endpoints (`/api/create`, `/api/join`, `/api/match`, `/api/state`, `/api/move`, `/api/leave`), account endpoints (`/api/auth/register`, `/api/auth/login`, `/api/auth/firebase`, `/api/auth/logout`), puzzle endpoints (`/api/puzzles/status`, `/api/puzzles/next`, `/api/puzzles/move`), and authenticated in-room voice signaling (`/api/voice/config`, `/api/voice/send`, `/api/voice/poll`). It is intentionally a small self-hosted prototype, not a horizontally scaled production service.

## Android build

Open this folder in Android Studio and let Gradle sync. The project is configured for Android Gradle Plugin 8.7.3 with Gradle 8.10.2 in `gradle/wrapper/gradle-wrapper.properties`, JDK 17 or later, Android SDK 35, NDK 27.0.12077973 and CMake 3.22.1. In Android Studio, use the Gradle wrapper distribution rather than a locally installed Gradle; Gradle 9.x is not compatible with this AGP version and can fail while Android Studio configures native C++ models. This repository does not include the wrapper launcher scripts or JAR. For command-line builds, install Gradle 8.10.2 and generate them with `gradle wrapper --gradle-version 8.10.2 --distribution-type bin`; then run `./gradlew` on macOS/Linux or `gradlew.bat` on Windows. Install the Android components from Android Studio's SDK Manager if prompted, then run the `app` configuration on an Android 6.0+ device or emulator with OpenGL ES 2.0 and internet access. If Android Studio reports that the SDK XML version is newer than its tools understand, update **Android SDK Command-line Tools (latest)** in SDK Manager; that warning is separate from the Gradle/AGP API incompatibility.

The native game uses C and a Java `NativeActivity` subclass to receive Android permission and Google Sign-In activity results. `NetworkBridge.java` uses Android's certificate-validating HTTPS API. The Google Services Gradle plugin reads `app/google-services.json`; its web OAuth client supplies Firebase Auth's Google ID-token request. Register the SHA-1 and SHA-256 fingerprints for each Android signing certificate in Firebase if Google Sign-In reports `DEVELOPER_ERROR`. Audio uses the pinned `io.getstream:stream-webrtc-android:1.3.10` WebRTC library; its WebRTC native libraries increase the Android package size. The app requests `RECORD_AUDIO` only when the player unmutes.

The Android Gradle `preBuild` task downloads the official Stockfish 19 NNUE file (about 98.5 MB) into generated assets and verifies its SHA-256; the network is not checked into this repository. The first Android build therefore needs access to the Stockfish networks repository, and the NNUE asset increases the install size. Stockfish source is vendored under `third_party/stockfish-19/` (GPLv3-or-later); the network file is published under CC0.

## Tests

Chess-engine rules tests include starting-position perft through depth 4, castling, en passant, promotion, checkmate and draw conditions:

```sh
gcc -std=c11 -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror \
  -fstack-protector-strong \
  -Iapp/src/main/cpp \
  app/src/main/cpp/chess_engine.c \
  app/src/main/cpp/tests/chess_engine_test.c \
  -o /tmp/knightforge_chess_tests
/tmp/knightforge_chess_tests
```

Build and run the backend smoke-test:

```sh
make -C server test
```

To keep the development server running locally, start it in one terminal and query the health endpoint from another:

```sh
make -C server
./server/chess_server
# second terminal:
curl http://127.0.0.1:8080/health
```

## Security notes

No offline APK can be guaranteed impossible to inspect, patch or repackage. This project does not claim to be uncrackable. Online **move legality and turn order are checked on the C server**, so changing only the client cannot make the server accept an illegal move; this is not engine-cheat detection and there is no rated-play anti-cheat system.

Defense in depth:

- The Android client uses HTTPS with the platform's normal certificate/hostname validation and disables cleartext traffic and app backups. It declares `INTERNET` and audio-routing permissions, and requests `RECORD_AUDIO` at runtime only after the user taps to unmute.
- The backend limits request/body sizes, concurrent workers, room-code guesses and session creation; room/player capacity is bounded. Player session tokens come from `/dev/urandom` and contain 256 random bits.
- The server defaults to loopback. Keep it behind Caddy (or another correctly configured TLS proxy), restrict port 8080 with the firewall, and keep the host updated.
- Release Android builds enable R8 code shrinking/obfuscation and resource shrinking; a narrow keep rule preserves the Java bridge methods that native C resolves by name. Release native builds use stack protection, hidden symbols, RELRO/NOW and no packaged native debug symbols. Release signing secrets are supplied out-of-repository.

Accounts are used only for puzzle login and server-tracked daily quota/progress; the project has no paid unlocks or multiplayer ratings. Firebase's `google-services.json` contains a public client API key, not a Firebase Admin credential; the C server verifies ID tokens with Identity Toolkit and issues its own opaque puzzle session. Never embed a service-account private key in the Android app. Passwords are hashed on the server and puzzle entitlements are not trusted to the client. If you add ratings or other valuable multiplayer entitlements, add abuse monitoring and anti-cheat review before opening them to the public.

### Release signing

A release signing key is **not** included. Configure these values in your local environment or an untracked `~/.gradle/gradle.properties` file; never commit them:

- `KNIGHTFORGE_STORE_FILE`
- `KNIGHTFORGE_STORE_PASSWORD`
- `KNIGHTFORGE_KEY_ALIAS`
- `KNIGHTFORGE_KEY_PASSWORD`

Then build from Android Studio or with `./gradlew :app:assembleRelease` if you have a Gradle wrapper available. Partial signing configuration fails Gradle configuration rather than silently switching keys. Without signing values, the release artifact is unsigned and unsuitable for distribution. Signing authenticates the update key; it does not prevent reverse engineering.
