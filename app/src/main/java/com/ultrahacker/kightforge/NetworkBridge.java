package com.ultrahacker.kightforge;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.SharedPreferences;
import android.text.InputFilter;
import android.text.InputType;
import android.widget.EditText;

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
import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.ScheduledFuture;
import java.util.concurrent.TimeUnit;

import javax.net.ssl.HttpsURLConnection;

/** Small HTTPS bridge. Chess state and rendering remain in C; the C server is authoritative. */
public final class NetworkBridge {
    public static final int EVENT_SERVER_URL = 1;
    public static final int EVENT_STATE = 2;
    public static final int EVENT_ERROR = 3;
    public static final int EVENT_JOIN_CODE = 4;
    public static final int EVENT_INFO = 5;

    private static final String PREFERENCES = "knight_forge_network";
    private static final String SERVER_URL_KEY = "server_url";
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

    private static volatile WeakReference<Activity> activityReference =
            new WeakReference<>(null);
    private static volatile String serverUrl = "";
    private static volatile String sessionToken = "";
    private static volatile String roomCode = "";
    private static volatile long lastSequence;
    private static volatile long operationGeneration;
    private static volatile ScheduledFuture<?> pollFuture;
    private static volatile long lastNetworkErrorTime;

    private NetworkBridge() {
    }

    public static void initialize(Activity activity, String compiledDefaultUrl) {
        if (activity == null) {
            return;
        }
        activityReference = new WeakReference<>(activity);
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
        emit(EVENT_SERVER_URL, serverUrl);
        emit(EVENT_INFO, serverUrl.isEmpty()
                ? "SET HTTPS SERVER URL" : "ONLINE SERVER READY");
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
        stopPolling();
        clearEventQueue();
        final long generation;
        synchronized (SESSION_LOCK) {
            generation = ++operationGeneration;
            sessionToken = "";
            roomCode = "";
            lastSequence = 0L;
            lastNetworkErrorTime = 0L;
        }
        emit(EVENT_INFO, "CONTACTING ONLINE SERVER");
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
        stopPolling();
        clearEventQueue();
        final String token;
        synchronized (SESSION_LOCK) {
            ++operationGeneration;
            token = sessionToken;
            sessionToken = "";
            roomCode = "";
            lastSequence = 0L;
            lastNetworkErrorTime = 0L;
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
        emit(EVENT_INFO, "ONLINE SESSION CLOSED");
    }

    public static void shutdown() {
        leaveRoom();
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
