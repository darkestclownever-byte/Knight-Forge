package com.ultrahacker.kightforge;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.text.InputFilter;
import android.text.InputType;
import android.util.Base64;
import android.view.ViewGroup;
import android.widget.EditText;
import android.widget.LinearLayout;

import com.google.android.gms.auth.api.signin.GoogleSignIn;
import com.google.android.gms.auth.api.signin.GoogleSignInAccount;
import com.google.android.gms.auth.api.signin.GoogleSignInClient;
import com.google.android.gms.auth.api.signin.GoogleSignInOptions;
import com.google.android.gms.common.SignInButton;
import com.google.android.gms.common.api.ApiException;
import com.google.firebase.auth.AuthCredential;
import com.google.firebase.auth.FirebaseAuth;
import com.google.firebase.auth.FirebaseUser;
import com.google.firebase.auth.GoogleAuthProvider;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.ref.WeakReference;
import java.net.URI;
import java.net.URL;
import java.net.URLEncoder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.ScheduledFuture;
import java.util.concurrent.TimeUnit;

import javax.net.ssl.HttpsURLConnection;

import org.webrtc.PeerConnection;

/** Small HTTPS bridge. Chess state and rendering remain in C; the C server is authoritative. */
public final class NetworkBridge {
    public static final int EVENT_SERVER_URL = 1;
    public static final int EVENT_STATE = 2;
    public static final int EVENT_ERROR = 3;
    public static final int EVENT_JOIN_CODE = 4;
    public static final int EVENT_INFO = 5;
    public static final int EVENT_VOICE_STATUS = 6;
    public static final int EVENT_ACCOUNT_STATUS = 7;
    public static final int EVENT_PUZZLE_STATUS = 8;
    public static final int EVENT_PUZZLE = 9;
    public static final int EVENT_PUZZLE_MOVE = 10;
    public static final int EVENT_BOT_STATUS = 11;

    private static final String PREFERENCES = "knight_forge_network";
    private static final String SERVER_URL_KEY = "server_url";
    private static final String ACCOUNT_TOKEN_KEY = "account_token";
    private static final String ACCOUNT_USERNAME_KEY = "account_username";
    private static final String ACCOUNT_PROVIDER_KEY = "account_provider";
    private static final String ACCOUNT_PROVIDER_PASSWORD = "password";
    private static final String ACCOUNT_PROVIDER_GOOGLE = "google";
    public static final int REQUEST_MICROPHONE_PERMISSION = 7304;
    public static final int REQUEST_GOOGLE_SIGN_IN = 7305;
    private static final int RESPONSE_LIMIT = 8192;
    private static final Object SESSION_LOCK = new Object();
    private static final Object EVENT_LOCK = new Object();
    private static final ArrayDeque<String> EVENT_QUEUE = new ArrayDeque<>();
    private static final int EVENT_QUEUE_LIMIT = 32;
    private static final ExecutorService NETWORK_EXECUTOR =
            Executors.newFixedThreadPool(3, runnable -> {
                Thread thread = new Thread(runnable, "KnightForge-HTTPS");
                thread.setDaemon(true);
                return thread;
            });
    private static final ScheduledExecutorService POLL_EXECUTOR =
            Executors.newSingleThreadScheduledExecutor(runnable -> {
                Thread thread = new Thread(runnable, "KnightForge-state-poll");
                thread.setDaemon(true);
                return thread;
            });
    private static final ExecutorService VOICE_NETWORK_EXECUTOR =
            Executors.newFixedThreadPool(2, runnable -> {
                Thread thread = new Thread(runnable, "KnightForge-voice-https");
                thread.setDaemon(true);
                return thread;
            });
    private static final ScheduledExecutorService VOICE_POLL_EXECUTOR =
            Executors.newSingleThreadScheduledExecutor(runnable -> {
                Thread thread = new Thread(runnable, "KnightForge-voice-poll");
                thread.setDaemon(true);
                return thread;
            });

    private static volatile WeakReference<Activity> activityReference =
            new WeakReference<>(null);
    private static volatile String serverUrl = "";
    private static volatile String sessionToken = "";
    private static volatile String roomCode = "";
    private static volatile long lastSequence;
    private static volatile int localSeat;
    private static volatile long operationGeneration;
    private static volatile ScheduledFuture<?> pollFuture;
    private static volatile long lastNetworkErrorTime;
    private static volatile long lastVoiceNetworkErrorTime;
    private static volatile VoiceChat voiceChat;
    private static volatile String voiceToken = "";
    private static volatile String voiceCallId = "";
    private static volatile long voiceGeneration;
    private static volatile long voiceSignalCursor;
    private static volatile ScheduledFuture<?> voicePollFuture;
    private static volatile boolean voiceUnavailable;
    private static volatile boolean voiceMuted = true;
    private static volatile boolean microphonePermissionGranted;
    private static volatile boolean hostPaused = true;
    private static volatile boolean microphonePermissionPending;
    private static volatile String accountToken = "";
    private static volatile String accountUsername = "";
    private static volatile String accountProvider = ACCOUNT_PROVIDER_PASSWORD;
    private static volatile String currentPuzzleId = "";
    private static volatile boolean pendingPuzzleOpen;
    private static volatile long puzzleGeneration;
    private static volatile boolean accountDialogOpen;
    private static volatile boolean accountSubmissionPending;
    private static volatile boolean googleSignInPending;
    private static volatile String pendingMicrophoneToken = "";
    private static volatile long pendingMicrophoneGeneration;

    private NetworkBridge() {
    }

    public static void initialize(Activity activity, String compiledDefaultUrl) {
        if (activity == null) {
            return;
        }
        activityReference = new WeakReference<>(activity);
        microphonePermissionGranted = activity.checkSelfPermission(
                Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED;
        SharedPreferences preferences = activity.getSharedPreferences(
                PREFERENCES, Context.MODE_PRIVATE);
        String saved = preferences.getString(SERVER_URL_KEY, "");
        String candidate = saved == null || saved.trim().isEmpty()
                ? compiledDefaultUrl : saved;
        try {
            serverUrl = normalizeServerUrl(candidate);
        } catch (IllegalArgumentException exception) {
            serverUrl = "";
        }
        accountToken = preferences.getString(ACCOUNT_TOKEN_KEY, "");
        accountUsername = preferences.getString(ACCOUNT_USERNAME_KEY, "");
        accountProvider = preferences.getString(ACCOUNT_PROVIDER_KEY,
                ACCOUNT_PROVIDER_PASSWORD);
        if (!ACCOUNT_PROVIDER_PASSWORD.equals(accountProvider) &&
                !ACCOUNT_PROVIDER_GOOGLE.equals(accountProvider)) {
            accountProvider = ACCOUNT_PROVIDER_PASSWORD;
        }
        if (accountToken == null || !accountToken.matches("[0-9a-f]{64}") ||
                accountUsername == null || accountUsername.isEmpty()) {
            accountToken = "";
            accountUsername = "";
            accountProvider = ACCOUNT_PROVIDER_PASSWORD;
        }
        emit(EVENT_SERVER_URL, serverUrl);
        emit(EVENT_ACCOUNT_STATUS, accountToken.isEmpty()
                ? "SIGNED_OUT" : accountUsername);
        emit(EVENT_INFO, serverUrl.isEmpty()
                ? "SET HTTPS SERVER URL" : "ONLINE SERVER READY");
        StockfishBridge.prepare(activity);
    }

    public static void createRoom() {
        startSession("/api/create", "");
    }

    public static void joinRoom(String code) {
        if (code == null) {
            emit(EVENT_ERROR, "ROOM CODE REQUIRED");
            return;
        }
        final String cleaned = code.trim().toUpperCase(Locale.ROOT);
        if (!cleaned.matches("[A-HJ-NP-Z2-9]{8}")) {
            emit(EVENT_ERROR, "ENTER THE 8-CHARACTER CODE");
            return;
        }
        startSession("/api/join", "code=" + encode(cleaned));
    }

    public static void quickMatch() {
        startSession("/api/match", "");
    }

    private static void startSession(String path, String formBody) {
        stopVoiceSession(true);
        stopPolling();
        clearEventQueue();
        final long generation;
        synchronized (SESSION_LOCK) {
            generation = ++operationGeneration;
            sessionToken = "";
            roomCode = "";
            localSeat = 0;
            lastSequence = 0L;
            lastNetworkErrorTime = 0L;
            microphonePermissionPending = false;
            pendingMicrophoneToken = "";
            voiceMuted = true;
            voiceUnavailable = false;
        }
        emit(EVENT_INFO, "CONTACTING ONLINE SERVER");
        emit(EVENT_VOICE_STATUS, "MIC_MUTED");
        NETWORK_EXECUTOR.execute(() -> {
            try {
                requireConfiguredServer();
                String response = request("POST", path, formBody);
                String[] fields = response.split("\\|", -1);
                if (fields.length != 6 || !"SESSION".equals(fields[0]) ||
                        !fields[1].matches("[0-9a-f]{64}") ||
                        !fields[2].matches("[A-HJ-NP-Z2-9]{8}") ||
                        !("1".equals(fields[3]) || "-1".equals(fields[3]))) {
                    throw new IOException(friendlyError(response));
                }
                synchronized (SESSION_LOCK) {
                    if (generation != operationGeneration) {
                        return;
                    }
                    sessionToken = fields[1];
                    roomCode = fields[2];
                    localSeat = "1".equals(fields[3]) ? 0 : 1;
                    lastSequence = parseLong(fields[5]);
                }
                pollStateOnce();
                synchronized (SESSION_LOCK) {
                    if (generation == operationGeneration) {
                        startPolling();
                    }
                }
            } catch (IOException | IllegalArgumentException exception) {
                synchronized (SESSION_LOCK) {
                    if (generation == operationGeneration) {
                        emit(EVENT_ERROR, friendlyError(exception.getMessage()));
                    }
                }
            }
        });
    }

    public static void sendMove(int from, int to, int promotion) {
        final String token = sessionToken;
        final long expectedSequence = lastSequence;
        if (token.isEmpty()) {
            emit(EVENT_ERROR, "NO ONLINE GAME SESSION");
            return;
        }
        if (from < 0 || from > 63 || to < 0 || to > 63 ||
                (promotion != 0 && promotion != 2 && promotion != 3 &&
                 promotion != 4 && promotion != 5)) {
            emit(EVENT_ERROR, "INVALID MOVE");
            return;
        }
        NETWORK_EXECUTOR.execute(() -> {
            try {
                String body = "token=" + token + "&from=" + from + "&to=" + to +
                        "&promotion=" + promotion + "&seq=" + expectedSequence;
                String response = request("POST", "/api/move", body);
                String[] fields = response.split("\\|", -1);
                if (fields.length != 2 || !"OK".equals(fields[0])) {
                    throw new IOException(friendlyError(response));
                }
                synchronized (SESSION_LOCK) {
                    if (!token.equals(sessionToken)) {
                        return;
                    }
                    lastSequence = Math.max(lastSequence, parseLong(fields[1]));
                }
                pollStateOnce();
            } catch (IOException | IllegalArgumentException exception) {
                if (token.equals(sessionToken)) {
                    emit(EVENT_ERROR, friendlyError(exception.getMessage()));
                    pollStateOnce();
                }
            }
        });
    }

    public static void syncNow() {
        if (!sessionToken.isEmpty()) {
            NETWORK_EXECUTOR.execute(NetworkBridge::pollStateOnce);
        }
    }

    public static void leaveRoom() {
        stopVoiceSession(true);
        stopPolling();
        clearEventQueue();
        final String token;
        synchronized (SESSION_LOCK) {
            ++operationGeneration;
            token = sessionToken;
            sessionToken = "";
            roomCode = "";
            localSeat = 0;
            lastSequence = 0L;
            lastNetworkErrorTime = 0L;
            microphonePermissionPending = false;
            pendingMicrophoneToken = "";
            voiceMuted = true;
            voiceUnavailable = false;
        }
        if (!token.isEmpty()) {
            NETWORK_EXECUTOR.execute(() -> {
                try {
                    request("POST", "/api/leave", "token=" + token);
                } catch (IOException ignored) {
                    // The server expires abandoned waiting rooms; leaving should remain responsive.
                }
            });
        }
        emit(EVENT_VOICE_STATUS, "MIC_MUTED");
        emit(EVENT_INFO, "ONLINE SESSION CLOSED");
    }

    public static void toggleVoice() {
        final String token = sessionToken;
        if (token.isEmpty()) {
            emit(EVENT_VOICE_STATUS, "VOICE_UNAVAILABLE");
            return;
        }
        if (!voiceMuted) {
            voiceMuted = true;
            VoiceChat current = voiceChat;
            if (current != null) {
                current.setMicrophoneEnabled(false);
            }
            emit(EVENT_VOICE_STATUS, "MIC_MUTED");
            return;
        }
        if (voiceUnavailable) {
            emit(EVENT_VOICE_STATUS, "VOICE_UNAVAILABLE");
            return;
        }
        Activity activity = activityReference.get();
        if (activity == null) {
            emit(EVENT_VOICE_STATUS, "VOICE_UNAVAILABLE");
            return;
        }
        final long generation = operationGeneration;
        activity.runOnUiThread(() -> {
            if (!token.equals(sessionToken) || generation != operationGeneration ||
                    voiceUnavailable) {
                return;
            }
            if (activity.checkSelfPermission(Manifest.permission.RECORD_AUDIO) ==
                    PackageManager.PERMISSION_GRANTED) {
                microphonePermissionGranted = true;
                enableMicrophone(token, generation);
                return;
            }
            synchronized (SESSION_LOCK) {
                if (microphonePermissionPending || !token.equals(sessionToken) ||
                        generation != operationGeneration) {
                    return;
                }
                microphonePermissionPending = true;
                pendingMicrophoneToken = token;
                pendingMicrophoneGeneration = generation;
            }
            try {
                activity.requestPermissions(
                        new String[]{Manifest.permission.RECORD_AUDIO},
                        REQUEST_MICROPHONE_PERMISSION);
            } catch (RuntimeException exception) {
                synchronized (SESSION_LOCK) {
                    microphonePermissionPending = false;
                    pendingMicrophoneToken = "";
                }
                emit(EVENT_VOICE_STATUS, "MIC_PERMISSION_DENIED");
            }
        });
    }

    public static void onHostPaused() {
        hostPaused = true;
        if (!voiceMuted) {
            voiceMuted = true;
            VoiceChat current = voiceChat;
            if (current != null) {
                current.setMicrophoneEnabled(false);
            }
            emit(EVENT_VOICE_STATUS, "MIC_MUTED");
        }
    }

    public static void onHostResumed() {
        hostPaused = false;
    }

    public static void onMicrophonePermissionResult(boolean granted) {
        final String token;
        final long generation;
        synchronized (SESSION_LOCK) {
            if (!microphonePermissionPending) {
                return;
            }
            microphonePermissionPending = false;
            token = pendingMicrophoneToken;
            generation = pendingMicrophoneGeneration;
            pendingMicrophoneToken = "";
        }
        if (!granted) {
            if (token.equals(sessionToken) && generation == operationGeneration) {
                voiceMuted = true;
                emit(EVENT_VOICE_STATUS, "MIC_PERMISSION_DENIED");
            }
            return;
        }
        microphonePermissionGranted = true;
        enableMicrophone(token, generation);
    }

    private static void enableMicrophone(String token, long generation) {
        final VoiceChat current;
        synchronized (SESSION_LOCK) {
            if (token == null || !token.equals(sessionToken) ||
                    generation != operationGeneration || voiceUnavailable || hostPaused) {
                return;
            }
            voiceMuted = false;
            current = voiceChat;
        }
        if (current != null) {
            current.grantMicrophonePermission();
            current.setMicrophoneEnabled(true);
        }
        emit(EVENT_VOICE_STATUS, "MIC_LIVE");
    }

    public static void shutdown() {
        leaveRoom();
        StockfishBridge.shutdown();
        activityReference = new WeakReference<>(null);
    }

    public static void promptJoinCode() {
        Activity activity = activityReference.get();
        if (activity == null) {
            emit(EVENT_ERROR, "APP WINDOW NOT READY");
            return;
        }
        activity.runOnUiThread(() -> {
            EditText input = new EditText(activity);
            input.setSingleLine(true);
            input.setInputType(InputType.TYPE_CLASS_TEXT |
                    InputType.TYPE_TEXT_FLAG_CAP_CHARACTERS);
            input.setFilters(new InputFilter[]{
                    new InputFilter.AllCaps(), new InputFilter.LengthFilter(8)
            });
            input.setHint("8-character room code");
            new AlertDialog.Builder(activity)
                    .setTitle("Join online room")
                    .setView(input)
                    .setNegativeButton("Cancel", (dialog, which) -> dialog.dismiss())
                    .setPositiveButton("Join", (dialog, which) -> {
                        String code = input.getText().toString().trim()
                                .toUpperCase(Locale.ROOT);
                        emit(EVENT_JOIN_CODE, code);
                    })
                    .show();
        });
    }

    public static void promptServerUrl() {
        Activity activity = activityReference.get();
        if (activity == null) {
            emit(EVENT_ERROR, "APP WINDOW NOT READY");
            return;
        }
        activity.runOnUiThread(() -> {
            EditText input = new EditText(activity);
            input.setSingleLine(true);
            input.setInputType(InputType.TYPE_CLASS_TEXT |
                    InputType.TYPE_TEXT_VARIATION_URI);
            input.setText(serverUrl);
            input.setSelection(input.getText().length());
            input.setHint("https://chess.your-domain.com");
            new AlertDialog.Builder(activity)
                    .setTitle("HTTPS server URL")
                    .setMessage("Enter the public URL of your deployed C server.")
                    .setView(input)
                    .setNegativeButton("Cancel", (dialog, which) -> dialog.dismiss())
                    .setPositiveButton("Save", (dialog, which) -> {
                        try {
                            String normalized = normalizeServerUrl(
                                    input.getText().toString());
                            if (normalized.isEmpty()) {
                                throw new IllegalArgumentException("SERVER URL REQUIRED");
                            }
                            serverUrl = normalized;
                            Activity current = activityReference.get();
                            if (current != null) {
                                current.getSharedPreferences(PREFERENCES, Context.MODE_PRIVATE)
                                        .edit().putString(SERVER_URL_KEY, normalized).apply();
                            }
                            leaveRoom();
                            emit(EVENT_SERVER_URL, normalized);
                            emit(EVENT_INFO, "SERVER URL SAVED");
                        } catch (IllegalArgumentException exception) {
                            emit(EVENT_ERROR, friendlyError(exception.getMessage()));
                        }
                    })
                    .show();
        });
    }

    public static void promptAccount() {
        Activity activity = activityReference.get();
        if (activity == null) {
            emit(EVENT_ERROR, "APP WINDOW NOT READY");
            return;
        }
        if (!accountToken.isEmpty()) {
            final boolean googleAccount =
                    ACCOUNT_PROVIDER_GOOGLE.equals(accountProvider);
            activity.runOnUiThread(() -> new AlertDialog.Builder(activity)
                    .setTitle(googleAccount ? "Google account" : "Knight Forge account")
                    .setMessage(googleAccount
                            ? "Signed in with Google. Puzzle solves today: three free solves, " +
                              "tracked by the server."
                            : "Signed in as " + accountUsername + ". Puzzle solves today: " +
                              "three free solves, tracked by the server.")
                    .setNegativeButton("Change account", (dialog, which) -> {
                        clearAccount(true);
                        showAccountCredentials(activity, false);
                    })
                    .setNeutralButton("Sign out", (dialog, which) -> clearAccount(true))
                    .setPositiveButton("Done", (dialog, which) -> dialog.dismiss())
                    .show());
            return;
        }
        showAccountCredentials(activity, false);
    }

    public static void onActivityResult(Activity activity, int requestCode,
                                        int resultCode, Intent data) {
        if (requestCode != REQUEST_GOOGLE_SIGN_IN) {
            return;
        }
        googleSignInPending = false;
        if (activity == null || resultCode != Activity.RESULT_OK || data == null) {
            failGoogleSignIn("GOOGLE SIGN IN CANCELLED");
            return;
        }

        final GoogleSignInAccount googleAccount;
        try {
            googleAccount = GoogleSignIn.getSignedInAccountFromIntent(data)
                    .getResult(ApiException.class);
        } catch (ApiException | RuntimeException exception) {
            failGoogleSignIn("GOOGLE SIGN IN FAILED");
            return;
        }
        if (googleAccount == null || googleAccount.getIdToken() == null ||
                googleAccount.getIdToken().isEmpty()) {
            failGoogleSignIn("GOOGLE ID TOKEN UNAVAILABLE");
            return;
        }

        try {
            AuthCredential credential = GoogleAuthProvider.getCredential(
                    googleAccount.getIdToken(), null);
            FirebaseAuth.getInstance().signInWithCredential(credential)
                    .addOnCompleteListener(activity, authTask -> {
                        if (!authTask.isSuccessful()) {
                            failGoogleSignIn("FIREBASE SIGN IN FAILED");
                            return;
                        }
                        FirebaseUser user = FirebaseAuth.getInstance().getCurrentUser();
                        if (user == null) {
                            failGoogleSignIn("FIREBASE ACCOUNT UNAVAILABLE");
                            return;
                        }
                        user.getIdToken(false).addOnCompleteListener(activity, tokenTask -> {
                            if (!tokenTask.isSuccessful() || tokenTask.getResult() == null ||
                                    tokenTask.getResult().getToken() == null) {
                                failGoogleSignIn("FIREBASE ID TOKEN UNAVAILABLE");
                                return;
                            }
                            exchangeFirebaseAccount(tokenTask.getResult().getToken());
                        });
                    });
        } catch (RuntimeException exception) {
            failGoogleSignIn("FIREBASE SIGN IN FAILED");
        }
    }

    private static boolean startGoogleSignIn(Activity activity) {
        if (activity == null || accountSubmissionPending || googleSignInPending) {
            return false;
        }
        try {
            String webClientId = activity.getString(R.string.default_web_client_id);
            if (webClientId.trim().isEmpty()) {
                throw new IllegalStateException("Google OAuth web client is missing");
            }
            GoogleSignInClient client = createGoogleSignInClient(activity, webClientId);
            Intent signInIntent = client.getSignInIntent();
            googleSignInPending = true;
            accountSubmissionPending = true;
            activity.startActivityForResult(signInIntent, REQUEST_GOOGLE_SIGN_IN);
            return true;
        } catch (RuntimeException exception) {
            failGoogleSignIn("GOOGLE SIGN IN NOT CONFIGURED");
            return false;
        }
    }

    private static GoogleSignInClient createGoogleSignInClient(
            Activity activity, String webClientId) {
        GoogleSignInOptions options = new GoogleSignInOptions.Builder(
                GoogleSignInOptions.DEFAULT_SIGN_IN)
                .requestIdToken(webClientId)
                .requestEmail()
                .build();
        return GoogleSignIn.getClient(activity, options);
    }

    private static void failGoogleSignIn(String message) {
        googleSignInPending = false;
        accountSubmissionPending = false;
        final boolean continueToPuzzles = pendingPuzzleOpen;
        pendingPuzzleOpen = false;
        if (continueToPuzzles) {
            emit(EVENT_PUZZLE, "ERROR|" + message);
        } else {
            emit(EVENT_ERROR, message);
        }
    }

    private static void exchangeFirebaseAccount(String idToken) {
        if (idToken == null || idToken.isEmpty()) {
            failGoogleSignIn("FIREBASE ID TOKEN UNAVAILABLE");
            return;
        }
        final boolean continueToPuzzles = pendingPuzzleOpen;
        NETWORK_EXECUTOR.execute(() -> {
            try {
                String response = request("POST", "/api/auth/firebase",
                        "id_token=" + encode(idToken));
                String[] fields = response.split("\\|", -1);
                if (fields.length != 3 || !"ACCOUNT".equals(fields[0]) ||
                        !fields[1].matches("[0-9a-f]{64}") ||
                        !fields[2].matches("[A-Za-z0-9_]{3,24}")) {
                    throw new IOException("INVALID GOOGLE ACCOUNT RESPONSE");
                }
                accountToken = fields[1];
                accountUsername = "GOOGLE_ACCOUNT";
                accountProvider = ACCOUNT_PROVIDER_GOOGLE;
                accountSubmissionPending = false;
                currentPuzzleId = "";
                Activity current = activityReference.get();
                if (current != null) {
                    current.getSharedPreferences(PREFERENCES, Context.MODE_PRIVATE)
                            .edit().putString(ACCOUNT_TOKEN_KEY, accountToken)
                            .putString(ACCOUNT_USERNAME_KEY, accountUsername)
                            .putString(ACCOUNT_PROVIDER_KEY, accountProvider).apply();
                }
                emit(EVENT_ACCOUNT_STATUS, accountUsername);
                emit(EVENT_INFO, "GOOGLE ACCOUNT SIGNED IN");
                if (continueToPuzzles && pendingPuzzleOpen) {
                    pendingPuzzleOpen = false;
                    requestPuzzleDeck();
                }
            } catch (IOException | IllegalArgumentException exception) {
                accountSubmissionPending = false;
                pendingPuzzleOpen = false;
                String error = friendlyFirebaseAccountError(exception.getMessage());
                if (continueToPuzzles) {
                    emit(EVENT_PUZZLE, "ERROR|" + error);
                } else {
                    emit(EVENT_ERROR, error);
                }
            }
        });
    }

    private static String friendlyFirebaseAccountError(String response) {
        if (response != null && response.startsWith("ERR|FIREBASE_NOT_CONFIGURED")) {
            return "SERVER GOOGLE LOGIN IS NOT CONFIGURED";
        }
        if (response != null && response.startsWith("ERR|FIREBASE_UNAVAILABLE")) {
            return "GOOGLE AUTH SERVICE UNAVAILABLE";
        }
        if (response != null && response.startsWith("ERR|INVALID_FIREBASE_TOKEN")) {
            return "GOOGLE LOGIN EXPIRED - TRY AGAIN";
        }
        if (response != null && response.startsWith("ERR|")) {
            return "GOOGLE ACCOUNT SIGN IN FAILED";
        }
        return friendlyAccountError(response);
    }

    public static void openPuzzles() {
        if (accountToken.isEmpty()) {
            pendingPuzzleOpen = true;
            Activity activity = activityReference.get();
            if (activity == null) {
                emit(EVENT_ERROR, "APP WINDOW NOT READY");
                return;
            }
            showAccountCredentials(activity, true);
            return;
        }
        requestPuzzleDeck();
    }

    public static void nextPuzzle() {
        if (accountToken.isEmpty()) {
            emit(EVENT_PUZZLE, "ERROR|LOGIN REQUIRED FOR PUZZLES");
            return;
        }
        requestPuzzleDeck();
    }

    public static void submitPuzzleMove(String uciMove) {
        final String token = accountToken;
        final String puzzle = currentPuzzleId;
        final long generation = puzzleGeneration;
        if (token.isEmpty() || puzzle.isEmpty() || uciMove == null ||
                !uciMove.matches("[a-h][1-8][a-h][1-8][qrbn]?")) {
            emit(EVENT_PUZZLE_MOVE, "ERROR|PUZZLE SESSION UNAVAILABLE");
            return;
        }
        NETWORK_EXECUTOR.execute(() -> {
            try {
                String body = "account_token=" + encode(token) + "&puzzle=" +
                        encode(puzzle) + "&move=" + encode(uciMove);
                String response = request("POST", "/api/puzzles/move", body);
                String[] fields = response.split("\\|", -1);
                if (fields.length != 6 || !"PUZZLE_MOVE".equals(fields[0]) ||
                        !("CORRECT".equals(fields[1]) || "WRONG".equals(fields[1]))) {
                    throw new IOException("INVALID PUZZLE RESPONSE");
                }
                if (generation != puzzleGeneration || !token.equals(accountToken) ||
                        !puzzle.equals(currentPuzzleId)) {
                    return;
                }
                emit(EVENT_PUZZLE_MOVE, response.substring("PUZZLE_MOVE|".length()));
                if ("1".equals(fields[3])) {
                    requestPuzzleStatus(token, generation);
                }
            } catch (IOException | IllegalArgumentException exception) {
                if (generation == puzzleGeneration && token.equals(accountToken)) {
                    handlePuzzleFailure(exception.getMessage(), generation);
                }
            }
        });
    }

    public static void reportStockfishStatus(boolean ready, String message) {
        emit(EVENT_BOT_STATUS, (ready ? "READY|" : "ERROR|") +
                (message == null ? "STOCKFISH STATUS" : message));
    }

    private static void showAccountCredentials(Activity activity, boolean openedFromPuzzles) {
        if (activity == null || accountDialogOpen || accountSubmissionPending) {
            return;
        }
        activity.runOnUiThread(() -> {
            if (accountDialogOpen || accountSubmissionPending) {
                return;
            }
            accountDialogOpen = true;
            LinearLayout fields = new LinearLayout(activity);
            fields.setOrientation(LinearLayout.VERTICAL);
            int inset = (int) (20.0f * activity.getResources().getDisplayMetrics().density);
            fields.setPadding(inset, inset / 2, inset, 0);

            SignInButton googleButton = new SignInButton(activity);
            googleButton.setSize(SignInButton.SIZE_WIDE);
            fields.addView(googleButton, new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

            EditText username = new EditText(activity);
            username.setSingleLine(true);
            username.setInputType(InputType.TYPE_CLASS_TEXT |
                    InputType.TYPE_TEXT_VARIATION_NORMAL);
            username.setFilters(new InputFilter[]{new InputFilter.LengthFilter(24)});
            username.setHint("Username (3 to 24 letters, digits, underscore)");
            fields.addView(username, new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

            EditText password = new EditText(activity);
            password.setSingleLine(true);
            password.setInputType(InputType.TYPE_CLASS_TEXT |
                    InputType.TYPE_TEXT_VARIATION_PASSWORD);
            password.setFilters(new InputFilter[]{new InputFilter.LengthFilter(128)});
            password.setHint("Password (at least 10 characters)");
            fields.addView(password, new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

            AlertDialog dialog = new AlertDialog.Builder(activity)
                    .setTitle("Sign in to solve puzzles")
                    .setMessage("Continue with Google or use a Knight Forge account. " +
                            "Three free puzzle solves per UTC day; progress is saved on the server.")
                    .setView(fields)
                    .setNegativeButton("Cancel", (dismissed, which) -> { })
                    .setNeutralButton("Create account", (dismissed, which) ->
                            submitAccount(username.getText().toString().trim(),
                                    password.getText().toString(), true))
                    .setPositiveButton("Sign in", (dismissed, which) ->
                            submitAccount(username.getText().toString().trim(),
                                    password.getText().toString(), false))
                    .create();
            dialog.setOnDismissListener(dismissed -> {
                accountDialogOpen = false;
                if (openedFromPuzzles && pendingPuzzleOpen && accountToken.isEmpty() &&
                        !accountSubmissionPending && !googleSignInPending) {
                    pendingPuzzleOpen = false;
                    emit(EVENT_PUZZLE, "ERROR|SIGN IN REQUIRED");
                }
            });
            dialog.show();
            googleButton.setOnClickListener(view -> {
                if (startGoogleSignIn(activity)) {
                    dialog.dismiss();
                }
            });
        });
    }

    private static void submitAccount(String username, String password, boolean register) {
        final boolean continueToPuzzles = pendingPuzzleOpen;
        accountSubmissionPending = true;
        if (!username.matches("[A-Za-z0-9_]{3,24}") || password.length() < 10 ||
                password.length() > 128) {
            accountSubmissionPending = false;
            if (continueToPuzzles) {
                pendingPuzzleOpen = false;
                emit(EVENT_PUZZLE, "ERROR|CHECK USERNAME AND PASSWORD LENGTH");
            } else {
                emit(EVENT_ERROR, "CHECK USERNAME AND PASSWORD LENGTH");
            }
            return;
        }
        NETWORK_EXECUTOR.execute(() -> {
            try {
                String endpoint = register ? "/api/auth/register" : "/api/auth/login";
                String body = "username=" + encode(username) + "&password=" + encode(password);
                String response = request("POST", endpoint, body);
                String[] fields = response.split("\\|", -1);
                if (fields.length != 3 || !"ACCOUNT".equals(fields[0]) ||
                        !fields[1].matches("[0-9a-f]{64}") ||
                        !fields[2].matches("[A-Za-z0-9_]{3,24}")) {
                    throw new IOException("INVALID ACCOUNT RESPONSE");
                }
                accountToken = fields[1];
                accountUsername = fields[2];
                accountProvider = ACCOUNT_PROVIDER_PASSWORD;
                accountSubmissionPending = false;
                currentPuzzleId = "";
                Activity current = activityReference.get();
                if (current != null) {
                    current.getSharedPreferences(PREFERENCES, Context.MODE_PRIVATE)
                            .edit().putString(ACCOUNT_TOKEN_KEY, accountToken)
                            .putString(ACCOUNT_USERNAME_KEY, accountUsername)
                            .putString(ACCOUNT_PROVIDER_KEY, accountProvider).apply();
                }
                emit(EVENT_ACCOUNT_STATUS, accountUsername);
                emit(EVENT_INFO, "ACCOUNT SIGNED IN");
                if (continueToPuzzles && pendingPuzzleOpen) {
                    pendingPuzzleOpen = false;
                    requestPuzzleDeck();
                }
            } catch (IOException | IllegalArgumentException exception) {
                accountSubmissionPending = false;
                if (continueToPuzzles) {
                    pendingPuzzleOpen = false;
                    emit(EVENT_PUZZLE, "ERROR|" +
                            friendlyAccountError(exception.getMessage()));
                } else {
                    emit(EVENT_ERROR, friendlyAccountError(exception.getMessage()));
                }
            }
        });
    }

    private static void clearAccount(boolean sendLogout) {
        final String oldToken = accountToken;
        final String oldProvider = accountProvider;
        accountToken = "";
        accountUsername = "";
        accountProvider = ACCOUNT_PROVIDER_PASSWORD;
        currentPuzzleId = "";
        pendingPuzzleOpen = false;
        accountSubmissionPending = false;
        googleSignInPending = false;
        ++puzzleGeneration;
        Activity activity = activityReference.get();
        if (ACCOUNT_PROVIDER_GOOGLE.equals(oldProvider)) {
            FirebaseAuth.getInstance().signOut();
            if (activity != null) {
                try {
                    String webClientId = activity.getString(R.string.default_web_client_id);
                    createGoogleSignInClient(activity, webClientId).signOut();
                } catch (RuntimeException ignored) {
                    // Firebase local sign-out has already completed.
                }
            }
        }
        if (activity != null) {
            activity.getSharedPreferences(PREFERENCES, Context.MODE_PRIVATE)
                    .edit().remove(ACCOUNT_TOKEN_KEY).remove(ACCOUNT_USERNAME_KEY)
                    .remove(ACCOUNT_PROVIDER_KEY).apply();
        }
        emit(EVENT_ACCOUNT_STATUS, "SIGNED_OUT");
        if (sendLogout && !oldToken.isEmpty()) {
            NETWORK_EXECUTOR.execute(() -> {
                try {
                    request("POST", "/api/auth/logout",
                            "account_token=" + encode(oldToken));
                } catch (IOException ignored) {
                    // Local sign-out is immediate; the server expires the session eventually.
                }
            });
        }
    }

    private static void requestPuzzleDeck() {
        final String token = accountToken;
        if (token.isEmpty()) {
            emit(EVENT_PUZZLE, "ERROR|LOGIN REQUIRED FOR PUZZLES");
            return;
        }
        final long generation = ++puzzleGeneration;
        currentPuzzleId = "";
        NETWORK_EXECUTOR.execute(() -> {
            try {
                String status = request("POST", "/api/puzzles/status",
                        "account_token=" + encode(token));
                String[] statusFields = status.split("\\|", -1);
                if (statusFields.length != 4 || !"PUZZLE_STATUS".equals(statusFields[0])) {
                    throw new IOException("INVALID PUZZLE STATUS");
                }
                int used = Integer.parseInt(statusFields[1]);
                int limit = Integer.parseInt(statusFields[2]);
                parseLong(statusFields[3]);
                if (used < 0 || limit != 3 || used > limit) {
                    throw new IOException("INVALID PUZZLE STATUS");
                }
                if (generation != puzzleGeneration || !token.equals(accountToken)) {
                    return;
                }
                emit(EVENT_PUZZLE_STATUS, statusFields[1] + "|" + statusFields[2] +
                        "|" + statusFields[3]);
                if (used >= limit) {
                    emit(EVENT_PUZZLE, "LIMIT");
                    return;
                }

                String puzzle = request("POST", "/api/puzzles/next",
                        "account_token=" + encode(token));
                String[] puzzleFields = puzzle.split("\\|", -1);
                if (puzzleFields.length != 6 || !"PUZZLE".equals(puzzleFields[0]) ||
                        !puzzleFields[2].matches("[0-9]{1,4}") ||
                        puzzleFields[3].isEmpty()) {
                    throw new IOException("INVALID PUZZLE DATA");
                }
                if (generation != puzzleGeneration || !token.equals(accountToken)) {
                    return;
                }
                currentPuzzleId = puzzleFields[1];
                emit(EVENT_PUZZLE, puzzle);
            } catch (IOException | IllegalArgumentException exception) {
                if (generation == puzzleGeneration && token.equals(accountToken)) {
                    handlePuzzleFailure(exception.getMessage(), generation);
                }
            }
        });
    }

    private static void requestPuzzleStatus(String token, long generation) {
        try {
            String response = request("POST", "/api/puzzles/status",
                    "account_token=" + encode(token));
            String[] fields = response.split("\\|", -1);
            if (fields.length == 4 && "PUZZLE_STATUS".equals(fields[0]) &&
                    generation == puzzleGeneration && token.equals(accountToken)) {
                emit(EVENT_PUZZLE_STATUS, fields[1] + "|" + fields[2] + "|" + fields[3]);
            }
        } catch (IOException ignored) {
            // The solved result has already been acknowledged; refresh on the next puzzle tap.
        }
    }

    private static void handlePuzzleFailure(String message, long generation) {
        if (generation != puzzleGeneration) {
            return;
        }
        if (message != null && message.startsWith("ERR|DAILY_LIMIT|")) {
            String[] fields = message.split("\\|", -1);
            if (fields.length == 5) {
                emit(EVENT_PUZZLE_STATUS, fields[2] + "|" + fields[3] + "|" + fields[4]);
                emit(EVENT_PUZZLE, "LIMIT");
                return;
            }
        }
        if (message != null && (message.startsWith("ERR|LOGIN_REQUIRED") ||
                message.startsWith("ERR|INVALID_TOKEN"))) {
            clearAccount(false);
            emit(EVENT_PUZZLE, "ERROR|SIGN IN AGAIN TO CONTINUE");
            return;
        }
        emit(EVENT_PUZZLE, "ERROR|" + friendlyAccountError(message));
    }

    private static String friendlyAccountError(String response) {
        if (response == null) {
            return "ACCOUNT OR PUZZLE REQUEST FAILED";
        }
        if (response.startsWith("ERR|USERNAME_TAKEN")) {
            return "USERNAME IS ALREADY REGISTERED";
        }
        if (response.startsWith("ERR|USERNAME_OR_PASSWORD_INVALID")) {
            return "USERNAME OR PASSWORD DOES NOT MEET THE RULES";
        }
        if (response.startsWith("ERR|INVALID_CREDENTIALS")) {
            return "USERNAME OR PASSWORD IS INCORRECT";
        }
        if (response.startsWith("ERR|LOGIN_REQUIRED") ||
                response.startsWith("ERR|INVALID_TOKEN")) {
            return "SIGN IN AGAIN TO CONTINUE";
        }
        if (response.startsWith("ERR|DAILY_LIMIT")) {
            return "THREE FREE PUZZLES SOLVED TODAY";
        }
        if (response.startsWith("SET HTTPS SERVER URL")) {
            return "SET HTTPS SERVER URL";
        }
        if (response.startsWith("ERR|")) {
            return "ACCOUNT OR PUZZLE REQUEST REJECTED";
        }
        return friendlyError(response);
    }

    private static void startPolling() {
        stopPolling();
        pollFuture = POLL_EXECUTOR.scheduleWithFixedDelay(
                NetworkBridge::pollStateOnce, 1500L, 1500L, TimeUnit.MILLISECONDS);
    }

    private static void stopPolling() {
        ScheduledFuture<?> current = pollFuture;
        pollFuture = null;
        if (current != null) {
            current.cancel(true);
        }
    }

    private static void ensureVoiceSession(String token, int seat) {
        if (token == null || token.isEmpty() || seat < 0 || seat > 1) {
            return;
        }
        final long generation;
        synchronized (SESSION_LOCK) {
            if (!token.equals(sessionToken) || token.equals(voiceToken) ||
                    voiceUnavailable) {
                return;
            }
            voiceToken = token;
            voiceCallId = "";
            voiceSignalCursor = 0L;
            voiceUnavailable = false;
            voiceMuted = true;
            generation = ++voiceGeneration;
        }
        emit(EVENT_VOICE_STATUS, "VOICE_CONNECTING");
        emit(EVENT_VOICE_STATUS, "MIC_MUTED");
        VOICE_NETWORK_EXECUTOR.execute(() -> {
            try {
                String response = request("POST", "/api/voice/config", "token=" + token);
                String[] fields = response.split("\\|", -1);
                if (fields.length != 5 || !"VOICE_CONFIG".equals(fields[0])) {
                    throw new IOException(friendlyError(response));
                }
                List<PeerConnection.IceServer> iceServers = buildIceServers(
                        fields[1], fields[2], fields[3], fields[4]);
                Activity activity = activityReference.get();
                if (activity == null) {
                    throw new IOException("APP WINDOW NOT READY");
                }
                boolean hasMicrophonePermission = activity.checkSelfPermission(
                        Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED;
                microphonePermissionGranted = hasMicrophonePermission;
                VoiceChat chat = new VoiceChat(activity, seat, new VoiceChat.Listener() {
                    @Override
                    public void onSignal(String callId, String kind, String data) {
                        sendVoiceSignal(token, generation, callId, kind, data);
                    }

                    @Override
                    public void onStatus(String status) {
                        if (generation != voiceGeneration || !token.equals(voiceToken)) {
                            return;
                        }
                        if ("VOICE_UNAVAILABLE".equals(status)) {
                            voiceUnavailable = true;
                            voiceMuted = true;
                        } else if ("VOICE_CONNECTED".equals(status)) {
                            voiceUnavailable = false;
                        } else if ("VOICE_DISCONNECTED".equals(status) ||
                                "MIC_UNAVAILABLE".equals(status) ||
                                "MIC_PERMISSION_DENIED".equals(status)) {
                            voiceMuted = true;
                        }
                        emit(EVENT_VOICE_STATUS, status);
                    }
                });
                synchronized (SESSION_LOCK) {
                    if (generation != voiceGeneration ||
                            !token.equals(voiceToken) || !token.equals(sessionToken)) {
                        chat.close();
                        return;
                    }
                    voiceChat = chat;
                }
                chat.start(iceServers, hasMicrophonePermission, voiceMuted);
                if (!voiceMuted && hasMicrophonePermission) {
                    chat.setMicrophoneEnabled(true);
                }
                startVoicePolling(token, generation);
            } catch (IOException | RuntimeException exception) {
                markVoiceUnavailable(token, generation);
            }
        });
    }

    private static List<PeerConnection.IceServer> buildIceServers(
            String stunUri, String turnUris, String username, String credential)
            throws IOException {
        List<PeerConnection.IceServer> result = new ArrayList<>();
        try {
            result.add(PeerConnection.IceServer.builder(stunUri).createIceServer());
            for (String uri : turnUris.split(",", -1)) {
                if (uri.isEmpty()) {
                    throw new IllegalArgumentException("Empty TURN URI");
                }
                result.add(PeerConnection.IceServer.builder(uri)
                        .setUsername(username).setPassword(credential).createIceServer());
            }
        } catch (RuntimeException exception) {
            throw new IOException("INVALID VOICE RELAY CONFIGURATION", exception);
        }
        if (result.isEmpty()) {
            throw new IOException("VOICE RELAY CONFIGURATION REQUIRED");
        }
        return result;
    }

    private static void startVoicePolling(String token, long generation) {
        synchronized (SESSION_LOCK) {
            if (generation != voiceGeneration || !token.equals(voiceToken)) {
                return;
            }
            ScheduledFuture<?> previous = voicePollFuture;
            if (previous != null) {
                previous.cancel(true);
            }
            voicePollFuture = VOICE_POLL_EXECUTOR.scheduleWithFixedDelay(
                    () -> pollVoiceOnce(token, generation), 200L, 350L,
                    TimeUnit.MILLISECONDS);
        }
    }

    private static void pollVoiceOnce(String token, long generation) {
        if (generation != voiceGeneration || !token.equals(voiceToken)) {
            return;
        }
        try {
            String body = "token=" + token + "&after=" + voiceSignalCursor;
            String response = request("POST", "/api/voice/poll", body);
            String[] fields = response.split("\\|", -1);
            if (fields.length == 2 && "EMPTY".equals(fields[0])) {
                updateVoiceCursor(token, generation, parseLong(fields[1]));
                return;
            }
            if (fields.length != 6 || !"VOICE".equals(fields[0]) ||
                    !fields[3].matches("[0-9a-fA-F]{32}") ||
                    !fields[4].matches("offer|answer|candidate|mic|bye")) {
                throw new IOException("INVALID VOICE SIGNAL RESPONSE");
            }
            long id = parseLong(fields[1]);
            int senderSeat = Integer.parseInt(fields[2]);
            if (senderSeat < 0 || senderSeat > 1 || senderSeat == localSeat) {
                throw new IOException("INVALID VOICE SIGNAL SENDER");
            }
            updateVoiceCursor(token, generation, id);
            final String data;
            try {
                data = new String(Base64.decode(fields[5], Base64.NO_WRAP),
                        StandardCharsets.UTF_8);
            } catch (IllegalArgumentException exception) {
                throw new IOException("INVALID VOICE SIGNAL DATA", exception);
            }
            VoiceChat current = voiceChat;
            if (generation == voiceGeneration && token.equals(voiceToken) &&
                    current != null) {
                current.receiveSignal(fields[3], fields[4], data);
            }
        } catch (IOException | IllegalArgumentException exception) {
            if (generation == voiceGeneration && token.equals(voiceToken)) {
                long now = System.currentTimeMillis();
                if (now - lastVoiceNetworkErrorTime > 8000L) {
                    lastVoiceNetworkErrorTime = now;
                    emit(EVENT_VOICE_STATUS, "VOICE_RECONNECTING");
                }
            }
        }
    }

    private static void updateVoiceCursor(String token, long generation, long id) {
        synchronized (SESSION_LOCK) {
            if (generation == voiceGeneration && token.equals(voiceToken)) {
                voiceSignalCursor = Math.max(voiceSignalCursor, id);
            }
        }
    }

    private static void sendVoiceSignal(String token, long generation, String callId,
                                        String kind, String data) {
        if (callId == null || !callId.matches("[0-9a-fA-F]{32}") ||
                kind == null || generation != voiceGeneration ||
                !token.equals(voiceToken)) {
            return;
        }
        voiceCallId = callId;
        VOICE_NETWORK_EXECUTOR.execute(() -> {
            if (generation != voiceGeneration || !token.equals(voiceToken)) {
                return;
            }
            try {
                postVoiceSignal(token, callId, kind, data);
            } catch (IOException exception) {
                reportVoiceNetworkError(token, generation);
            }
        });
    }

    private static void postVoiceSignal(String token, String callId, String kind,
                                        String data) throws IOException {
        String encoded = Base64.encodeToString(
                (data == null ? "" : data).getBytes(StandardCharsets.UTF_8),
                Base64.NO_WRAP);
        if (encoded.length() >= 4096) {
            throw new IOException("VOICE SIGNAL TOO LARGE");
        }
        String body = "token=" + token + "&call=" + callId + "&kind=" + kind +
                "&data=" + encode(encoded);
        String response = request("POST", "/api/voice/send", body);
        String[] fields = response.split("\\|", -1);
        if (fields.length != 2 || !"OK".equals(fields[0])) {
            throw new IOException(friendlyError(response));
        }
        parseLong(fields[1]);
    }

    private static void reportVoiceNetworkError(String token, long generation) {
        if (generation != voiceGeneration || !token.equals(voiceToken)) {
            return;
        }
        long now = System.currentTimeMillis();
        if (now - lastVoiceNetworkErrorTime > 8000L) {
            lastVoiceNetworkErrorTime = now;
            emit(EVENT_VOICE_STATUS, "VOICE_RECONNECTING");
        }
    }

    private static void markVoiceUnavailable(String token, long generation) {
        synchronized (SESSION_LOCK) {
            if (generation != voiceGeneration || !token.equals(voiceToken)) {
                return;
            }
            voiceUnavailable = true;
            voiceMuted = true;
        }
        emit(EVENT_VOICE_STATUS, "VOICE_UNAVAILABLE");
    }

    private static void stopVoicePolling() {
        final ScheduledFuture<?> current;
        synchronized (SESSION_LOCK) {
            current = voicePollFuture;
            voicePollFuture = null;
        }
        if (current != null) {
            current.cancel(true);
        }
    }

    private static void stopVoiceSession(boolean notifyOpponent) {
        stopVoicePolling();
        final String oldToken;
        final String oldCallId;
        final VoiceChat oldChat;
        synchronized (SESSION_LOCK) {
            oldToken = voiceToken.isEmpty() ? sessionToken : voiceToken;
            oldChat = voiceChat;
            String activeCall = oldChat == null ? "" : oldChat.getActiveCallId();
            oldCallId = voiceCallId.isEmpty() ? activeCall : voiceCallId;
            voiceChat = null;
            voiceToken = "";
            voiceCallId = "";
            voiceSignalCursor = 0L;
            voiceUnavailable = false;
            voiceMuted = true;
            ++voiceGeneration;
        }
        if (oldChat != null) {
            oldChat.close();
        }
        if (notifyOpponent && !oldToken.isEmpty() &&
                oldCallId.matches("[0-9a-fA-F]{32}")) {
            VOICE_NETWORK_EXECUTOR.execute(() -> {
                try {
                    postVoiceSignal(oldToken, oldCallId, "bye", "");
                } catch (IOException ignored) {
                    // The chess session leave still proceeds if signaling is unreachable.
                }
            });
        }
        if (oldChat != null || !oldCallId.isEmpty()) {
            emit(EVENT_VOICE_STATUS, "VOICE_DISCONNECTED");
        }
    }

    private static void pollStateOnce() {
        final String token = sessionToken;
        if (token.isEmpty()) {
            return;
        }
        try {
            String response = request("POST", "/api/state", "token=" + token);
            String[] fields = response.split("\\|", -1);
            if (fields.length != 14 || !"STATE".equals(fields[0])) {
                throw new IOException(friendlyError(response));
            }
            final long sequence = parseLong(fields[1]);
            synchronized (SESSION_LOCK) {
                if (!token.equals(sessionToken)) {
                    return;
                }
                lastSequence = Math.max(lastSequence, sequence);
            }
            lastNetworkErrorTime = 0L;
            emit(EVENT_STATE, response);
            if ("ACTIVE".equals(fields[2])) {
                ensureVoiceSession(token, localSeat);
            } else if ("FINISHED".equals(fields[2]) ||
                    "ABANDONED".equals(fields[2])) {
                if (token.equals(voiceToken)) {
                    stopVoiceSession(false);
                }
            }
        } catch (IOException | IllegalArgumentException exception) {
            if (!token.equals(sessionToken)) {
                return;
            }
            long now = System.currentTimeMillis();
            if (now - lastNetworkErrorTime > 8000L) {
                lastNetworkErrorTime = now;
                emit(EVENT_ERROR, friendlyError(exception.getMessage()));
            }
        }
    }

    private static void requireConfiguredServer() throws IOException {
        if (serverUrl.isEmpty()) {
            throw new IOException("SET HTTPS SERVER URL");
        }
    }

    private static String request(String method, String path, String body)
            throws IOException {
        requireConfiguredServer();
        HttpsURLConnection connection = null;
        try {
            URL url = new URL(serverUrl + path);
            connection = (HttpsURLConnection) url.openConnection();
            connection.setRequestMethod(method);
            connection.setConnectTimeout(5000);
            connection.setReadTimeout(7000);
            connection.setUseCaches(false);
            connection.setInstanceFollowRedirects(false);
            connection.setRequestProperty("Accept", "text/plain");
            connection.setRequestProperty("Cache-Control", "no-store");
            if ("POST".equals(method)) {
                byte[] bytes = (body == null ? "" : body)
                        .getBytes(StandardCharsets.UTF_8);
                connection.setDoOutput(true);
                connection.setRequestProperty("Content-Type",
                        "application/x-www-form-urlencoded; charset=utf-8");
                connection.setFixedLengthStreamingMode(bytes.length);
                try (OutputStream output = connection.getOutputStream()) {
                    output.write(bytes);
                }
            }
            int status = connection.getResponseCode();
            InputStream stream = status >= 200 && status < 300
                    ? connection.getInputStream() : connection.getErrorStream();
            String response = stream == null ? "" : readLimited(stream);
            if (status < 200 || status >= 300) {
                throw new IOException(response.isEmpty()
                        ? "HTTP " + status : response);
            }
            return response.trim();
        } finally {
            if (connection != null) {
                connection.disconnect();
            }
        }
    }

    private static String readLimited(InputStream input) throws IOException {
        try (InputStream stream = input;
             ByteArrayOutputStream output = new ByteArrayOutputStream()) {
            byte[] buffer = new byte[1024];
            int total = 0;
            int count;
            while ((count = stream.read(buffer)) != -1) {
                total += count;
                if (total > RESPONSE_LIMIT) {
                    throw new IOException("SERVER RESPONSE TOO LARGE");
                }
                output.write(buffer, 0, count);
            }
            return new String(output.toByteArray(), StandardCharsets.UTF_8);
        }
    }

    private static String normalizeServerUrl(String candidate) {
        if (candidate == null || candidate.trim().isEmpty()) {
            return "";
        }
        String value = candidate.trim();
        while (value.endsWith("/")) {
            value = value.substring(0, value.length() - 1);
        }
        final URI uri;
        try {
            uri = URI.create(value);
        } catch (IllegalArgumentException exception) {
            throw new IllegalArgumentException("INVALID HTTPS SERVER URL");
        }
        if (!"https".equalsIgnoreCase(uri.getScheme()) || uri.getHost() == null ||
                uri.getUserInfo() != null || uri.getQuery() != null ||
                uri.getFragment() != null) {
            throw new IllegalArgumentException("USE A VALID HTTPS SERVER URL");
        }
        return value;
    }

    private static String encode(String value) {
        try {
            return URLEncoder.encode(value, "UTF-8");
        } catch (Exception exception) {
            return value;
        }
    }

    private static long parseLong(String value) throws IOException {
        try {
            long parsed = Long.parseLong(value);
            if (parsed < 0L) {
                throw new NumberFormatException("negative");
            }
            return parsed;
        } catch (NumberFormatException exception) {
            throw new IOException("INVALID SERVER SEQUENCE");
        }
    }

    private static String friendlyError(String response) {
        if (response == null || response.isEmpty()) {
            return "SERVER UNREACHABLE";
        }
        if ("SET HTTPS SERVER URL".equals(response)) {
            return "SET HTTPS SERVER URL";
        }
        if ("INVALID HTTPS SERVER URL".equals(response) ||
                "USE A VALID HTTPS SERVER URL".equals(response)) {
            return "USE A VALID HTTPS URL";
        }
        if (response.startsWith("ERR|")) {
            String code = response.substring(4).trim();
            switch (code) {
                case "ROOM_NOT_AVAILABLE": return "ROOM NOT AVAILABLE";
                case "TRY_LATER": return "TOO MANY ROOM-CODE ATTEMPTS";
                case "STALE_STATE": return "STATE CHANGED - SYNCING";
                case "NOT_YOUR_TURN": return "WAIT FOR YOUR TURN";
                case "ILLEGAL_MOVE": return "MOVE REJECTED BY SERVER";
                case "SESSION_EXPIRED": return "SESSION EXPIRED - REJOIN";
                case "SERVER_BUSY":
                case "BUSY": return "SERVER BUSY - TRY AGAIN";
                case "INVALID_CODE": return "INVALID ROOM CODE";
                case "INVALID_MOVE": return "INVALID MOVE";
                case "GAME_NOT_ACTIVE": return "GAME IS NOT ACTIVE";
                case "RANDOM_SOURCE": return "SERVER RANDOM SOURCE ERROR";
                case "VOICE_UNAVAILABLE": return "VOICE RELAY NOT CONFIGURED";
                case "VOICE_BUSY": return "VOICE SIGNALING BUSY";
                case "INVALID_VOICE_SIGNAL":
                case "INVALID_VOICE_POLL": return "VOICE SIGNAL REJECTED";
                default: return "SERVER REQUEST REJECTED";
            }
        }
        if (response.startsWith("HTTP ")) {
            return "SERVER REQUEST FAILED";
        }
        return "SERVER UNREACHABLE";
    }

    private static void clearEventQueue() {
        synchronized (EVENT_LOCK) {
            EVENT_QUEUE.clear();
        }
    }

    private static void emit(int type, String payload) {
        String safePayload = payload == null ? "" : payload.replace('\n', ' ').replace('\r', ' ');
        synchronized (EVENT_LOCK) {
            if (EVENT_QUEUE.size() >= EVENT_QUEUE_LIMIT) {
                EVENT_QUEUE.removeFirst();
            }
            EVENT_QUEUE.addLast(type + "|" + safePayload);
        }
    }

    public static String pollEvent() {
        synchronized (EVENT_LOCK) {
            return EVENT_QUEUE.pollFirst();
        }
    }
}
