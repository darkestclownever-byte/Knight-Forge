# Knight Forge Android integration

The Knight Forge Android build uses one application ID in debug and release:
`com.ultrahacker.knightforge`. Android Firebase options point to the `knight-forge` project. The
Knight Forge Firebase account is separate from the existing Lichess OAuth account.

## One-time Firebase setup

1. In Firebase Console for project `knight-forge`, open **Authentication → Sign-in method** and
   enable both **Email/Password** and **Google**. Set a project support email for Google sign-in.
2. In **Project settings → General → Your apps → Android app**, add the SHA-1 fingerprints for the
   debug key, your release key, and the Play App Signing key (if distributing through Play). The
   standard debug certificate can be inspected from PowerShell with:

   ```powershell
   keytool -list -v -keystore "$env:USERPROFILE\.android\debug.keystore" `
     -alias androiddebugkey -storepass android -keypass android
   ```

   For release, run `keytool -list -v -keystore <path-to-release-keystore>` and enter its password
   locally when prompted. For Play distribution, also copy the App signing certificate SHA-1 from
   **Play Console → App integrity**. Add all relevant fingerprints in Firebase. Keep the package
   name `com.ultrahacker.knightforge` unchanged.
3. Download a fresh `google-services.json` from the Android app settings and replace
   `android/app/google-services.json`. Confirm it contains an OAuth web client entry (`client_type`
   `3`); the Android Google Sign-In plugin uses this for Firebase ID-token sign-in. The current file
   already has a web client entry, but refresh it after enabling Google and adding fingerprints.
4. Create/enable the Cloud Firestore database in the same project.
5. From a workstation with the Firebase CLI installed and authenticated, at the repository root,
   deploy the repository's owner-only profile rules manually:

   ```powershell
   npm install --global firebase-tools
   firebase login
   firebase deploy --only firestore:rules --project knight-forge
   ```

   This is a direct Firebase CLI deployment; no GitHub Actions workflow is involved. The rules
   allow each signed-in user to read/write only their own `users/{uid}` profile and deny every other
   collection until it has an explicit access model. Do not put Firebase passwords, OAuth tokens, or
   service-account keys in this repository or in chat. The API's ID-token verification does not need
   a service-account key.

## Manual VPS deployment (PowerShell)

The deployed service must have `FIREBASE_PROJECT_ID=knight-forge`. The installer stores the database
under `/var/lib/knight-forge-api`; it replaces the app code and service configuration but leaves that
database directory intact. Use this procedure only for the Ubuntu/Debian VPS managed by
`backend/deploy/install-ubuntu.sh`. The SSH account must have passwordless `sudo`; the DNS name must
point to the VPS, and inbound ports 80/443 must be open for Nginx/Certbot.

From PowerShell at the repository root, set the SSH user/host locally (use your normal SSH key or
SSH agent; do not paste private keys into the commands):

```powershell
$VpsUser = '<your-ssh-user>'
$VpsHost = '<your-vps-hostname-or-ip>'
$ApiDomain = 'api.kptyagi.store'
$Target = "${VpsUser}@${VpsHost}"
$Stage = Join-Path $env:TEMP 'knightforge-api-deploy'

New-Item -ItemType Directory -Force $Stage | Out-Null
tar -czf (Join-Path $Stage 'backend.tar.gz') `
  --exclude='backend/.env' --exclude='backend/data' --exclude='backend/node_modules' `
  -C (Get-Location).Path backend
Copy-Item backend/deploy/install-ubuntu.sh (Join-Path $Stage 'install-ubuntu.sh')
@(
  'HOST=127.0.0.1',
  'PORT=8080',
  'DATABASE_PATH=/var/lib/knight-forge-api/knightforge.sqlite',
  'FIREBASE_PROJECT_ID=knight-forge'
) | Set-Content -Encoding ascii (Join-Path $Stage 'knightforge-api.env')

ssh $Target 'mkdir -m 700 -p /tmp/knightforge-api-deploy'
scp (Join-Path $Stage 'backend.tar.gz') `
    (Join-Path $Stage 'install-ubuntu.sh') `
    (Join-Path $Stage 'knightforge-api.env') `
    "${Target}:/tmp/knightforge-api-deploy/"
ssh $Target "sudo -n bash /tmp/knightforge-api-deploy/install-ubuntu.sh '$VpsUser' '$ApiDomain'"
Invoke-RestMethod "https://$ApiDomain/healthz"
```

Run `npm --prefix backend test` before deployment. The final command should report `status: ok` and
`database: ok`. To inspect the service after deployment, run
`ssh $Target 'sudo systemctl status knightforge-api --no-pager'`. Do not use the GitHub Actions deploy
workflow; the procedure above is manual.

## Android Studio and Gradle wrapper

The Android project includes the Gradle 9.5.1 wrapper. In Android Studio, set **Settings → Build,
Execution, Deployment → Build Tools → Gradle → Gradle JDK** to **Embedded JDK** (JDK 21), then sync
using **File → Sync Project with Gradle Files**. Open the repository root for Flutter work; open
`android/` as a Gradle project when you need to work directly on the native Android module.

To verify the wrapper from Android Studio's terminal on Windows PowerShell:

```powershell
cd android
.\gradlew.bat --version
.\gradlew.bat tasks
```

On macOS/Linux, use `./gradlew` from the `android/` directory:

```sh
cd android
./gradlew --version
./gradlew tasks
```

## Local Android build and checks

After adding/changing Firebase dependencies, refresh the Flutter lockfile and validate the client
from a machine with the project's Flutter 3.50.2 / Dart 3.14.2 toolchain:

```powershell
flutter pub get
flutter analyze lib/src/model/knight_forge_account.dart lib/src/model/knight_forge_api.dart lib/src/view/more/knight_forge_account_screen.dart lib/src/view/more/knight_forge_api_features.dart lib/src/view/more/knight_forge_api_screen.dart lib/src/view/more/more_tab_screen.dart test/model/knight_forge_api_test.dart
flutter test test/model/knight_forge_api_test.dart
flutter build apk --debug --dart-define=KNIGHTFORGE_API_BASE_URL=https://api.kptyagi.store
```

The default API origin is `https://api.kptyagi.store`. To use another HTTPS API origin locally, pass
`--dart-define=KNIGHTFORGE_API_BASE_URL=https://your-api.example`. Plain HTTP is accepted only for
`localhost` and `127.0.0.1` in the API client.

## Sign-in and current feature scope

- The Android account screen supports Firebase Email/Password and Google sign-in. A signed-in user
  can link both methods to the same Knight Forge Firebase account. Google sign-in does not replace
  Lichess OAuth. Protected API requests use the resulting Firebase ID token as a Bearer token.
- The account screen stores a private Firestore display-name profile. Test account creation/profile
  writes only after deploying `firestore.rules`.
- Personal API screens cover server puzzle reads/attempt progress, tournament creation/registration,
  and owner-controlled PGN studies. Import a lawful puzzle JSON dataset into the VPS API first if
  you want the puzzle list populated.
- The tournament endpoint supports registration only; it does not create pairings, rounds,
  standings, or live games. Studies are PGN documents without chapters or collaborative editing.
- Firebase friends/community, trusted online-game logic, and Knight Forge push delivery still need
  their own server-side implementations and reviewed Firestore rules; those collections remain
  denied by the current rules.
