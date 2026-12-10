package com.ultrahacker.kightforge;

import android.content.Context;
import android.media.AudioManager;
import android.media.MediaRecorder;

import org.json.JSONException;
import org.json.JSONObject;
import org.webrtc.AudioSource;
import org.webrtc.AudioTrack;
import org.webrtc.CandidatePairChangeEvent;
import org.webrtc.DataChannel;
import org.webrtc.IceCandidate;
import org.webrtc.IceCandidateErrorEvent;
import org.webrtc.MediaConstraints;
import org.webrtc.MediaStream;
import org.webrtc.MediaStreamTrack;
import org.webrtc.PeerConnection;
import org.webrtc.PeerConnectionFactory;
import org.webrtc.RtpReceiver;
import org.webrtc.RtpTransceiver;
import org.webrtc.SessionDescription;
import org.webrtc.SdpObserver;
import org.webrtc.audio.JavaAudioDeviceModule;

import java.security.SecureRandom;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.RejectedExecutionException;

/** Audio-only WebRTC peer for one authenticated Knight Forge match. */
final class VoiceChat {
    interface Listener {
        void onSignal(String callId, String kind, String data);
        void onStatus(String status);
    }

    private static final Object FACTORY_LOCK = new Object();
    private static boolean factoryInitialized;
    private static final int MAX_PENDING_CANDIDATES = 64;
    private static final SecureRandom SECURE_RANDOM = new SecureRandom();

    private final Context applicationContext;
    private final int localSeat;
    private final Listener listener;
    private final ExecutorService executor = Executors.newSingleThreadExecutor(runnable -> {
        Thread thread = new Thread(runnable, "KnightForge-WebRTC");
        thread.setDaemon(true);
        return thread;
    });
    private final ArrayDeque<IceCandidate> pendingCandidates = new ArrayDeque<>();
    private final ArrayDeque<PendingSignal> incomingSignals = new ArrayDeque<>();
    private final Map<String, ArrayDeque<IceCandidate>> earlyCandidates = new HashMap<>();

    private volatile boolean closed;
    private volatile String activeCallId = "";
    private volatile boolean microphoneMuted = true;
    private boolean microphonePermissionGranted;
    private boolean initialOfferStarted;
    private boolean initialNegotiationComplete;
    private boolean remoteDescriptionSet;
    private boolean offerInProgress;
    private boolean renegotiationPending;
    private long peerGeneration;

    private List<PeerConnection.IceServer> iceServers;
    private PeerConnectionFactory peerConnectionFactory;
    private JavaAudioDeviceModule audioDeviceModule;
    private PeerConnection peerConnection;
    private RtpTransceiver audioTransceiver;
    private AudioSource localAudioSource;
    private AudioTrack localAudioTrack;
    private AudioManager audioManager;
    private int previousAudioMode;
    private boolean previousSpeakerphoneOn;
    private boolean audioModeChanged;

    VoiceChat(Context context, int seat, Listener listener) {
        applicationContext = context.getApplicationContext();
        localSeat = seat;
        this.listener = listener;
    }

    void start(List<PeerConnection.IceServer> servers,
               boolean hasMicrophonePermission, boolean startMuted) {
        microphonePermissionGranted = hasMicrophonePermission;
        microphoneMuted = startMuted;
        iceServers = new ArrayList<>(servers);
        queue(() -> {
            if (closed) {
                return;
            }
            try {
                initializeFactory();
                activateAudioRoute();
                createPeerConnection();
                if (microphonePermissionGranted) {
                    createLocalAudioTrack();
                    if (!microphoneMuted && !audioTransceiver.setDirection(
                            RtpTransceiver.RtpTransceiverDirection.SEND_RECV)) {
                        throw new IllegalStateException("Could not enable audio sender");
                    }
                }
                if (localSeat == 0) {
                    activeCallId = createCallId();
                    initialOfferStarted = true;
                    initialNegotiationComplete = false;
                    requestOffer();
                }
                emitStatus("VOICE_CONNECTING");
                drainIncomingSignals();
            } catch (RuntimeException exception) {
                emitStatus("VOICE_UNAVAILABLE");
                closed = true;
                activeCallId = "";
                try {
                    closeResources();
                } finally {
                    executor.shutdown();
                }
            }
        });
    }

    String getActiveCallId() {
        return activeCallId;
    }

    void grantMicrophonePermission() {
        microphonePermissionGranted = true;
        queue(() -> {
            if (closed || peerConnection == null) {
                return;
            }
            try {
                createLocalAudioTrack();
                microphoneMuted = true;
                applyMicrophoneMute(true);
            } catch (RuntimeException exception) {
                emitStatus("MIC_UNAVAILABLE");
            }
        });
    }

    void setMicrophoneEnabled(boolean enabled) {
        microphoneMuted = !enabled;
        queue(() -> {
            if (closed) {
                return;
            }
            if (enabled && !microphonePermissionGranted) {
                microphoneMuted = true;
                emitStatus("MIC_PERMISSION_DENIED");
                return;
            }
            try {
                RtpTransceiver.RtpTransceiverDirection oldDirection = audioTransceiver == null
                        ? null : audioTransceiver.getDirection();
                if (enabled && peerConnection != null) {
                    createLocalAudioTrack();
                }
                applyMicrophoneMute(!enabled);
                if (enabled && peerConnection != null && audioTransceiver != null &&
                        oldDirection != RtpTransceiver.RtpTransceiverDirection.SEND_RECV) {
                    if (!audioTransceiver.setDirection(
                            RtpTransceiver.RtpTransceiverDirection.SEND_RECV)) {
                        throw new IllegalStateException("Could not enable audio sender");
                    }
                    if (localSeat == 1 && !activeCallId.isEmpty()) {
                        emitSignal(activeCallId, "mic", "1");
                    } else if (localSeat == 0 && !initialNegotiationComplete) {
                        renegotiationPending = true;
                    }
                }
                emitStatus(enabled ? "MIC_LIVE" : "MIC_MUTED");
            } catch (RuntimeException exception) {
                microphoneMuted = true;
                applyMicrophoneMute(true);
                emitStatus("MIC_UNAVAILABLE");
            }
        });
    }

    void receiveSignal(String callId, String kind, String data) {
        if (closed || callId == null || kind == null || data == null) {
            return;
        }
        queue(() -> handleSignal(callId, kind, data));
    }

    void close() {
        if (closed) {
            return;
        }
        closed = true;
        activeCallId = "";
        queue(() -> {
            closeResources();
            emitStatus("VOICE_DISCONNECTED");
            executor.shutdown();
        });
    }

    private void initializeFactory() {
        synchronized (FACTORY_LOCK) {
            if (!factoryInitialized) {
                PeerConnectionFactory.initialize(
                        PeerConnectionFactory.InitializationOptions.builder(applicationContext)
                                .createInitializationOptions());
                factoryInitialized = true;
            }
        }
        audioDeviceModule = JavaAudioDeviceModule.builder(applicationContext)
                .setAudioSource(MediaRecorder.AudioSource.VOICE_COMMUNICATION)
                .setUseHardwareAcousticEchoCanceler(true)
                .setUseHardwareNoiseSuppressor(true)
                .setEnableVolumeLogger(false)
                .createAudioDeviceModule();
        peerConnectionFactory = PeerConnectionFactory.builder()
                .setAudioDeviceModule(audioDeviceModule)
                .createPeerConnectionFactory();
        if (peerConnectionFactory == null) {
            throw new IllegalStateException("Could not create WebRTC factory");
        }
    }

    private void activateAudioRoute() {
        audioManager = (AudioManager) applicationContext.getSystemService(
                Context.AUDIO_SERVICE);
        if (audioManager != null) {
            previousAudioMode = audioManager.getMode();
            previousSpeakerphoneOn = audioManager.isSpeakerphoneOn();
            audioManager.setMode(AudioManager.MODE_IN_COMMUNICATION);
            audioManager.setSpeakerphoneOn(true);
            audioModeChanged = true;
        }
    }

    private void createPeerConnection() {
        if (peerConnectionFactory == null) {
            throw new IllegalStateException("WebRTC is not initialized");
        }
        PeerConnection.RTCConfiguration configuration =
                new PeerConnection.RTCConfiguration(iceServers);
        configuration.sdpSemantics = PeerConnection.SdpSemantics.UNIFIED_PLAN;
        configuration.bundlePolicy = PeerConnection.BundlePolicy.MAXBUNDLE;
        configuration.rtcpMuxPolicy = PeerConnection.RtcpMuxPolicy.REQUIRE;
        final long generation = ++peerGeneration;
        peerConnection = peerConnectionFactory.createPeerConnection(configuration,
                new PeerConnection.Observer() {
                    @Override
                    public void onSignalingChange(PeerConnection.SignalingState state) {
                        postToExecutor(generation, () -> {
                            if (state == PeerConnection.SignalingState.STABLE &&
                                    renegotiationPending) {
                                renegotiationPending = false;
                                requestOffer();
                            }
                        });
                    }

                    @Override
                    public void onIceConnectionChange(
                            PeerConnection.IceConnectionState state) {
                        postToExecutor(generation, () -> handleIceState(state));
                    }

                    @Override
                    public void onIceConnectionReceivingChange(boolean receiving) {
                    }

                    @Override
                    public void onIceGatheringChange(
                            PeerConnection.IceGatheringState state) {
                    }

                    @Override
                    public void onIceCandidate(IceCandidate candidate) {
                        postToExecutor(generation, () -> sendCandidate(candidate));
                    }

                    @Override
                    public void onIceCandidatesRemoved(IceCandidate[] candidates) {
                    }

                    @Override
                    public void onAddStream(MediaStream stream) {
                    }

                    @Override
                    public void onRemoveStream(MediaStream stream) {
                    }

                    @Override
                    public void onDataChannel(DataChannel dataChannel) {
                        dataChannel.dispose();
                    }

                    @Override
                    public void onRenegotiationNeeded() {
                        postToExecutor(generation, () -> {
                            if (localSeat == 0 && initialNegotiationComplete) {
                                requestOffer();
                            }
                        });
                    }

                    @Override
                    public void onAddTrack(RtpReceiver receiver, MediaStream[] streams) {
                        enableRemoteAudio(receiver.getTrack());
                    }

                    @Override
                    public void onTrack(RtpTransceiver transceiver) {
                        enableRemoteAudio(transceiver.getReceiver().track());
                    }

                    @Override
                    public void onRemoveTrack(RtpReceiver receiver) {
                    }

                    @Override
                    public void onStandardizedIceConnectionChange(
                            PeerConnection.IceConnectionState state) {
                    }

                    @Override
                    public void onConnectionChange(
                            PeerConnection.PeerConnectionState state) {
                        if (state == PeerConnection.PeerConnectionState.FAILED) {
                            postToExecutor(generation, () -> {
                                applyMicrophoneMute(true);
                                emitStatus("VOICE_UNAVAILABLE");
                            });
                        }
                    }

                    @Override
                    public void onIceCandidateError(IceCandidateErrorEvent event) {
                    }

                    @Override
                    public void onSelectedCandidatePairChanged(
                            CandidatePairChangeEvent event) {
                    }
                });
        if (peerConnection == null) {
            throw new IllegalStateException("Could not create WebRTC peer");
        }
        audioTransceiver = peerConnection.addTransceiver(
                MediaStreamTrack.MediaType.MEDIA_TYPE_AUDIO,
                new RtpTransceiver.RtpTransceiverInit(
                        RtpTransceiver.RtpTransceiverDirection.RECV_ONLY));
        if (audioTransceiver == null) {
            throw new IllegalStateException("Could not create audio transceiver");
        }
    }

    private void createLocalAudioTrack() {
        if (peerConnectionFactory == null || audioTransceiver == null) {
            return;
        }
        if (localAudioTrack == null) {
            MediaConstraints constraints = new MediaConstraints();
            constraints.mandatory.add(new MediaConstraints.KeyValuePair(
                    "googEchoCancellation", "true"));
            constraints.mandatory.add(new MediaConstraints.KeyValuePair(
                    "googNoiseSuppression", "true"));
            constraints.mandatory.add(new MediaConstraints.KeyValuePair(
                    "googAutoGainControl", "true"));
            localAudioSource = peerConnectionFactory.createAudioSource(constraints);
            if (localAudioSource == null) {
                throw new IllegalStateException("Could not create microphone source");
            }
            localAudioTrack = peerConnectionFactory.createAudioTrack(
                    "knightforge-audio", localAudioSource);
            if (localAudioTrack == null) {
                throw new IllegalStateException("Could not create microphone track");
            }
            localAudioTrack.setEnabled(false);
            audioDeviceModule.setMicrophoneMute(true);
        }
        if (audioTransceiver.getSender().track() != localAudioTrack &&
                !audioTransceiver.getSender().setTrack(localAudioTrack, false)) {
            throw new IllegalStateException("Could not attach microphone track");
        }
    }

    private void applyMicrophoneMute(boolean muted) {
        microphoneMuted = muted;
        if (localAudioTrack != null) {
            localAudioTrack.setEnabled(!muted);
        }
        if (audioDeviceModule != null) {
            audioDeviceModule.setMicrophoneMute(muted);
        }
    }

    private void handleSignal(String callId, String kind, String data) {
        if (closed) {
            return;
        }
        if (peerConnectionFactory == null) {
            if (incomingSignals.size() < MAX_PENDING_CANDIDATES) {
                incomingSignals.addLast(new PendingSignal(callId, kind, data));
            }
            return;
        }
        if ("offer".equals(kind) && localSeat == 1) {
            handleOffer(callId, data);
            return;
        }
        if ("candidate".equals(kind)) {
            handleCandidate(callId, data);
            return;
        }
        if (!callId.equals(activeCallId)) {
            return;
        }
        if ("answer".equals(kind) && localSeat == 0) {
            setRemoteDescription(new SessionDescription(
                    SessionDescription.Type.ANSWER, data), callId, false);
        } else if ("mic".equals(kind) && localSeat == 0 && "1".equals(data)) {
            requestOffer();
        } else if ("bye".equals(kind)) {
            applyMicrophoneMute(true);
            activeCallId = "";
            resetPeerConnection();
            earlyCandidates.clear();
            emitStatus("VOICE_DISCONNECTED");
        }
    }

    private void drainIncomingSignals() {
        while (!closed && peerConnectionFactory != null && !incomingSignals.isEmpty()) {
            PendingSignal signal = incomingSignals.removeFirst();
            handleSignal(signal.callId, signal.kind, signal.data);
        }
    }

    private void handleOffer(String callId, String sdp) {
        if (!callId.equals(activeCallId)) {
            activeCallId = callId;
            resetPeerConnection();
            try {
                createPeerConnection();
                if (microphonePermissionGranted) {
                    createLocalAudioTrack();
                    if (!microphoneMuted && !audioTransceiver.setDirection(
                            RtpTransceiver.RtpTransceiverDirection.SEND_RECV)) {
                        throw new IllegalStateException("Could not enable audio sender");
                    }
                }
                ArrayDeque<IceCandidate> early = earlyCandidates.remove(callId);
                if (early != null) {
                    while (!early.isEmpty() &&
                            pendingCandidates.size() < MAX_PENDING_CANDIDATES) {
                        pendingCandidates.addLast(early.removeFirst());
                    }
                }
                earlyCandidates.clear();
            } catch (RuntimeException exception) {
                emitStatus("VOICE_UNAVAILABLE");
                return;
            }
        }
        setRemoteDescription(new SessionDescription(SessionDescription.Type.OFFER, sdp),
                callId, true);
    }

    private void setRemoteDescription(SessionDescription description, String callId,
                                      boolean createAnswer) {
        PeerConnection current = peerConnection;
        if (current == null) {
            return;
        }
        current.setRemoteDescription(new SimpleSdpObserver() {
            @Override
            public void onSetSuccess() {
                queue(() -> {
                    if (closed || !callId.equals(activeCallId) ||
                            current != peerConnection) {
                        return;
                    }
                    remoteDescriptionSet = true;
                    flushPendingCandidates();
                    if (createAnswer) {
                        createAnswer(callId);
                    } else {
                        initialNegotiationComplete = true;
                        if (renegotiationPending) {
                            renegotiationPending = false;
                            requestOffer();
                        }
                    }
                });
            }

            @Override
            public void onSetFailure(String error) {
                queue(() -> {
                    if (!closed && callId.equals(activeCallId)) {
                        emitStatus("VOICE_UNAVAILABLE");
                    }
                });
            }
        }, description);
    }

    private void createAnswer(String callId) {
        PeerConnection current = peerConnection;
        if (current == null) {
            return;
        }
        current.createAnswer(new SimpleSdpObserver() {
                    @Override
                    public void onCreateSuccess(SessionDescription description) {
                        queue(() -> {
                            if (closed || !callId.equals(activeCallId) ||
                                    current != peerConnection) {
                                return;
                            }
                            current.setLocalDescription(new SimpleSdpObserver() {
                                @Override
                                public void onSetSuccess() {
                                    if (!closed && callId.equals(activeCallId)) {
                                        emitSignal(callId, "answer", description.description);
                                    }
                                }

                                @Override
                                public void onSetFailure(String error) {
                                    if (!closed && callId.equals(activeCallId)) {
                                        emitStatus("VOICE_UNAVAILABLE");
                                    }
                                }
                            }, description);
                        });
                    }

            @Override
            public void onCreateFailure(String error) {
                if (!closed && callId.equals(activeCallId)) {
                    emitStatus("VOICE_UNAVAILABLE");
                }
            }
        }, new MediaConstraints());
    }

    private void handleCandidate(String callId, String data) {
        final IceCandidate candidate;
        try {
            JSONObject json = new JSONObject(data);
            String mid = json.optString("mid", "");
            int line = json.getInt("line");
            String sdp = json.getString("sdp");
            candidate = new IceCandidate(mid, line, sdp);
        } catch (JSONException | RuntimeException exception) {
            return;
        }
        if (!callId.equals(activeCallId)) {
            if (localSeat == 1 && activeCallId.isEmpty()) {
                ArrayDeque<IceCandidate> candidates = earlyCandidates.get(callId);
                if (candidates == null) {
                    candidates = new ArrayDeque<>();
                    earlyCandidates.put(callId, candidates);
                }
                if (candidates.size() < MAX_PENDING_CANDIDATES) {
                    candidates.addLast(candidate);
                }
                if (earlyCandidates.size() > 4) {
                    String first = earlyCandidates.keySet().iterator().next();
                    earlyCandidates.remove(first);
                }
            }
            return;
        }
        addOrQueueCandidate(candidate);
    }

    private void addOrQueueCandidate(IceCandidate candidate) {
        if (remoteDescriptionSet && peerConnection != null) {
            peerConnection.addIceCandidate(candidate);
        } else if (pendingCandidates.size() < MAX_PENDING_CANDIDATES) {
            pendingCandidates.addLast(candidate);
        }
    }

    private void flushPendingCandidates() {
        if (peerConnection == null) {
            pendingCandidates.clear();
            return;
        }
        while (!pendingCandidates.isEmpty()) {
            peerConnection.addIceCandidate(pendingCandidates.removeFirst());
        }
    }

    private void requestOffer() {
        if (localSeat != 0 || closed || peerConnection == null ||
                activeCallId.isEmpty() || !initialOfferStarted) {
            return;
        }
        if (offerInProgress || peerConnection.signalingState() !=
                PeerConnection.SignalingState.STABLE) {
            renegotiationPending = true;
            return;
        }
        renegotiationPending = false;
        offerInProgress = true;
        final String callId = activeCallId;
        PeerConnection current = peerConnection;
        current.createOffer(new SimpleSdpObserver() {
            @Override
            public void onCreateSuccess(SessionDescription description) {
                queue(() -> {
                    if (closed || !callId.equals(activeCallId) ||
                            current != peerConnection) {
                        offerInProgress = false;
                        return;
                    }
                    current.setLocalDescription(new SimpleSdpObserver() {
                        @Override
                        public void onSetSuccess() {
                            queue(() -> {
                                if (!closed && callId.equals(activeCallId) &&
                                        current == peerConnection) {
                                    offerInProgress = false;
                                    emitSignal(callId, "offer", description.description);
                                    if (renegotiationPending && current.signalingState() ==
                                            PeerConnection.SignalingState.STABLE) {
                                        renegotiationPending = false;
                                        requestOffer();
                                    }
                                }
                            });
                        }

                        @Override
                        public void onSetFailure(String error) {
                            queue(() -> {
                                offerInProgress = false;
                                if (!closed && callId.equals(activeCallId)) {
                                    emitStatus("VOICE_UNAVAILABLE");
                                }
                            });
                        }
                    }, description);
                });
            }

            @Override
            public void onCreateFailure(String error) {
                queue(() -> {
                    offerInProgress = false;
                    if (!closed && callId.equals(activeCallId)) {
                        emitStatus("VOICE_UNAVAILABLE");
                    }
                });
            }
        }, new MediaConstraints());
    }

    private void sendCandidate(IceCandidate candidate) {
        if (activeCallId.isEmpty()) {
            return;
        }
        try {
            JSONObject json = new JSONObject();
            json.put("mid", candidate.sdpMid == null ? "" : candidate.sdpMid);
            json.put("line", candidate.sdpMLineIndex);
            json.put("sdp", candidate.sdp);
            emitSignal(activeCallId, "candidate", json.toString());
        } catch (JSONException exception) {
            emitStatus("VOICE_UNAVAILABLE");
        }
    }

    private void handleIceState(PeerConnection.IceConnectionState state) {
        if (state == PeerConnection.IceConnectionState.CONNECTED ||
                state == PeerConnection.IceConnectionState.COMPLETED) {
            emitStatus("VOICE_CONNECTED");
        } else if (state == PeerConnection.IceConnectionState.DISCONNECTED) {
            emitStatus("VOICE_RECONNECTING");
        } else if (state == PeerConnection.IceConnectionState.FAILED) {
            applyMicrophoneMute(true);
            emitStatus("VOICE_UNAVAILABLE");
        } else if (state == PeerConnection.IceConnectionState.CLOSED) {
            emitStatus("VOICE_DISCONNECTED");
        }
    }

    private void enableRemoteAudio(MediaStreamTrack track) {
        if (track instanceof AudioTrack) {
            ((AudioTrack) track).setEnabled(true);
        }
    }

    private void resetPeerConnection() {
        ++peerGeneration;
        PeerConnection old = peerConnection;
        peerConnection = null;
        audioTransceiver = null;
        remoteDescriptionSet = false;
        offerInProgress = false;
        renegotiationPending = false;
        initialOfferStarted = localSeat == 0;
        initialNegotiationComplete = false;
        pendingCandidates.clear();
        if (old != null) {
            try {
                old.close();
            } catch (RuntimeException ignored) {
                // Continue disposing even if libwebrtc already closed the connection.
            }
            try {
                old.dispose();
            } catch (RuntimeException ignored) {
                // Continue cleaning up the remaining media resources.
            }
        }
    }

    private void closeResources() {
        try {
            resetPeerConnection();
        } catch (RuntimeException ignored) {
            peerConnection = null;
            audioTransceiver = null;
        }
        incomingSignals.clear();
        earlyCandidates.clear();
        if (localAudioTrack != null) {
            try {
                localAudioTrack.setEnabled(false);
                localAudioTrack.dispose();
            } catch (RuntimeException ignored) {
                // Release the remaining resources even after a native teardown error.
            }
            localAudioTrack = null;
        }
        if (localAudioSource != null) {
            try {
                localAudioSource.dispose();
            } catch (RuntimeException ignored) {
                // Native cleanup is best-effort during Activity shutdown.
            }
            localAudioSource = null;
        }
        if (peerConnectionFactory != null) {
            try {
                peerConnectionFactory.dispose();
            } catch (RuntimeException ignored) {
                // Continue releasing the audio module and route.
            }
            peerConnectionFactory = null;
        }
        if (audioDeviceModule != null) {
            try {
                audioDeviceModule.setMicrophoneMute(true);
                audioDeviceModule.release();
            } catch (RuntimeException ignored) {
                // The module may already have been released by native shutdown.
            }
            audioDeviceModule = null;
        }
        if (audioModeChanged && audioManager != null) {
            try {
                audioManager.setSpeakerphoneOn(previousSpeakerphoneOn);
                audioManager.setMode(previousAudioMode);
            } catch (RuntimeException ignored) {
                // Audio routing is restored best-effort when the Activity exits.
            }
            audioModeChanged = false;
        }
    }

    private void queue(Runnable action) {
        try {
            executor.execute(action);
        } catch (RejectedExecutionException ignored) {
            // Late native callbacks after cleanup have no work left to perform.
        }
    }

    private void postToExecutor(long generation, Runnable action) {
        if (closed) {
            return;
        }
        queue(() -> {
            if (!closed && generation == peerGeneration) {
                action.run();
            }
        });
    }

    private void emitSignal(String callId, String kind, String data) {
        if (!closed && callId != null && !callId.isEmpty()) {
            listener.onSignal(callId, kind, data == null ? "" : data);
        }
    }

    private void emitStatus(String status) {
        if (!closed) {
            listener.onStatus(status);
        }
    }

    private static String createCallId() {
        byte[] random = new byte[16];
        SECURE_RANDOM.nextBytes(random);
        StringBuilder output = new StringBuilder(32);
        for (byte value : random) {
            output.append(String.format(java.util.Locale.ROOT, "%02x", value & 0xff));
        }
        return output.toString();
    }

    private static final class PendingSignal {
        final String callId;
        final String kind;
        final String data;

        PendingSignal(String callId, String kind, String data) {
            this.callId = callId;
            this.kind = kind;
            this.data = data;
        }
    }

    private abstract static class SimpleSdpObserver implements SdpObserver {
        @Override
        public void onCreateSuccess(SessionDescription description) {
        }

        @Override
        public void onSetSuccess() {
        }

        @Override
        public void onCreateFailure(String error) {
        }

        @Override
        public void onSetFailure(String error) {
        }
    }
}
