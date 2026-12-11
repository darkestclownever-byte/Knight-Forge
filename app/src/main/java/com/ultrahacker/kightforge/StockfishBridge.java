package com.ultrahacker.kightforge;

import android.app.Activity;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/** Copies Stockfish's verified CC0 NNUE network to app-private storage for the native engine. */
final class StockfishBridge {
    static {
        // NativeActivity's native dlopen does not register JNI methods with this class loader.
        System.loadLibrary("knightforge");
    }

    private static final String TAG = "KnightForgeStockfish";
    private static final String NETWORK_FILE = "nn-1a298aa575a0.nnue";
    private static final String NETWORK_SHA256 =
            "1a298aa575a085434d29027978dc36867fe9c5bcea9376654b7a8eba1e52dfc2";
    private static final long NETWORK_SIZE = 98511183L;
    private static final ExecutorService PREPARE_EXECUTOR =
            Executors.newSingleThreadExecutor(runnable -> {
                Thread thread = new Thread(runnable, "KnightForge-Stockfish-setup");
                thread.setDaemon(true);
                return thread;
            });
    private static volatile boolean shutdownRequested;

    private StockfishBridge() {
    }

    static void prepare(Activity activity) {
        if (activity == null) {
            return;
        }
        shutdownRequested = false;
        PREPARE_EXECUTOR.execute(() -> prepareOnWorker(activity));
    }

    static void shutdown() {
        shutdownRequested = true;
        nativeShutdown();
    }

    private static void prepareOnWorker(Activity activity) {
        try {
            if (shutdownRequested) {
                return;
            }
            File engineDirectory = new File(activity.getFilesDir(), "stockfish");
            if (!engineDirectory.isDirectory() && !engineDirectory.mkdirs()) {
                throw new IOException("Cannot create Stockfish data directory");
            }
            File network = new File(engineDirectory, NETWORK_FILE);
            if (!isVerifiedNetwork(network)) {
                copyAndVerifyNetwork(activity, network);
            }
            if (shutdownRequested) {
                return;
            }
            if (!nativeInitialize(engineDirectory.getAbsolutePath())) {
                throw new IOException("Native Stockfish worker could not start");
            }
            if (shutdownRequested) {
                nativeShutdown();
            }
        } catch (IOException | NoSuchAlgorithmException | RuntimeException exception) {
            if (shutdownRequested) {
                return;
            }
            Log.e(TAG, "Stockfish setup failed", exception);
            NetworkBridge.reportStockfishStatus(false, "STOCKFISH DATA UNAVAILABLE");
        }
    }

    private static boolean isVerifiedNetwork(File network)
            throws IOException, NoSuchAlgorithmException {
        if (!network.isFile() || network.length() != NETWORK_SIZE) {
            return false;
        }
        MessageDigest digest = MessageDigest.getInstance("SHA-256");
        long bytesRead = 0L;
        try (InputStream input = new FileInputStream(network)) {
            byte[] buffer = new byte[1024 * 1024];
            int count;
            while ((count = input.read(buffer)) != -1) {
                digest.update(buffer, 0, count);
                bytesRead += count;
            }
        }
        return bytesRead == NETWORK_SIZE && NETWORK_SHA256.equals(toHex(digest.digest()));
    }

    private static void copyAndVerifyNetwork(Activity activity, File destination)
            throws IOException, NoSuchAlgorithmException {
        File temporary = new File(destination.getParentFile(), NETWORK_FILE + ".tmp");
        if (temporary.exists() && !temporary.delete()) {
            throw new IOException("Cannot replace temporary Stockfish network");
        }
        MessageDigest digest = MessageDigest.getInstance("SHA-256");
        long bytesCopied = 0L;
        try (InputStream input = activity.getAssets().open(NETWORK_FILE);
             FileOutputStream output = new FileOutputStream(temporary)) {
            byte[] buffer = new byte[1024 * 1024];
            int count;
            while ((count = input.read(buffer)) != -1) {
                output.write(buffer, 0, count);
                digest.update(buffer, 0, count);
                bytesCopied += count;
            }
            output.getFD().sync();
        }
        String sha256 = toHex(digest.digest());
        if (bytesCopied != NETWORK_SIZE || !NETWORK_SHA256.equals(sha256)) {
            temporary.delete();
            throw new IOException("Stockfish NNUE size or SHA-256 mismatch");
        }
        if (destination.exists() && !destination.delete()) {
            temporary.delete();
            throw new IOException("Cannot replace previous Stockfish network");
        }
        if (!temporary.renameTo(destination)) {
            temporary.delete();
            throw new IOException("Cannot install Stockfish network");
        }
    }

    private static String toHex(byte[] bytes) {
        StringBuilder result = new StringBuilder(bytes.length * 2);
        for (byte value : bytes) {
            result.append(String.format("%02x", value & 0xff));
        }
        return result.toString();
    }

    private static native boolean nativeInitialize(String engineDirectory);
    private static native void nativeShutdown();
}
