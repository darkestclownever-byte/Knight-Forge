# The native C layer loads this bridge by class name and invokes these methods by name.
-keep class com.ultrahacker.kightforge.NetworkBridge {
    public static void initialize(android.app.Activity, java.lang.String);
    public static void openPuzzles();
    public static void nextPuzzle();
    public static void submitPuzzleMove(java.lang.String);
    public static void promptAccount();
    public static void reportStockfishStatus(boolean, java.lang.String);
    public static void createRoom();
    public static void joinRoom(java.lang.String);
    public static void quickMatch();
    public static void sendMove(int, int, int);
    public static void syncNow();
    public static void leaveRoom();
    public static void shutdown();
    public static void promptJoinCode();
    public static void promptServerUrl();
    public static void toggleVoice();
    public static void onHostPaused();
    public static void onHostResumed();
    public static void onMicrophonePermissionResult(boolean);
    public static java.lang.String pollEvent();
}

-keep class com.ultrahacker.kightforge.StockfishBridge { *; }
-keep class com.ultrahacker.kightforge.KnightForgeActivity { *; }
