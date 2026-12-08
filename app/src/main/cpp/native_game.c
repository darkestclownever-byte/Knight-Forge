#include "chess_engine.h"
#include "game_view.h"

#include <android/input.h>
#include <android/log.h>
#include <android/native_activity.h>
#include <android/native_window.h>
#include <android_native_app_glue.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <jni.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LOG_TAG "KnightForge"
#define NETWORK_QUEUE_CAPACITY 32u
#define NETWORK_PAYLOAD_CAPACITY 1024u

#ifndef KNIGHTFORGE_API_URL
#define KNIGHTFORGE_API_URL ""
#endif

#define LOG_ERROR(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#define LOG_INFO(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

enum {
    NETWORK_EVENT_SERVER_URL = 1,
    NETWORK_EVENT_STATE = 2,
    NETWORK_EVENT_ERROR = 3,
    NETWORK_EVENT_JOIN_CODE = 4,
    NETWORK_EVENT_INFO = 5
};

typedef struct {
    ChessPosition position;
    ChessMove selected_moves[CHESS_MAX_MOVES];
    size_t selected_move_count;
    int selected_square;
    int pending_from;
    int pending_to;
    int last_from;
    int last_to;
    int local_side;
    int result;
    int online_state;
    ChessStatus status;
    uint64_t server_sequence;
    uint64_t pending_sequence;
    bool pending_promotion;
    bool move_pending;
    bool flipped;
    bool repetition_draw;
    char room_code[VIEW_ROOM_CODE_CAPACITY];
    char message[VIEW_MESSAGE_CAPACITY];
    char server_url[VIEW_SERVER_URL_CAPACITY];
} GameSession;

typedef struct {
    int type;
    char payload[NETWORK_PAYLOAD_CAPACITY];
} NetworkEvent;

typedef struct {
    struct android_app *app;
    EGLDisplay display;
    EGLSurface surface;
    EGLContext context;
    EGLConfig config;
    int width;
    int height;
    bool renderer_ready;
    bool animating;
    JNIEnv *jni_environment;
    bool jni_thread_attached;
    jclass network_bridge_class;
    jmethodID poll_event_method;
    GameSession game;
} AppState;

static pthread_mutex_t g_network_event_mutex = PTHREAD_MUTEX_INITIALIZER;
static NetworkEvent g_network_events[NETWORK_QUEUE_CAPACITY];
static size_t g_network_event_head;
static size_t g_network_event_count;

static void network_event_push(int type, const char *payload) {
    pthread_mutex_lock(&g_network_event_mutex);
    if (g_network_event_count == NETWORK_QUEUE_CAPACITY) {
        g_network_event_head = (g_network_event_head + 1u) % NETWORK_QUEUE_CAPACITY;
        --g_network_event_count;
    }
    const size_t index = (g_network_event_head + g_network_event_count) %
                         NETWORK_QUEUE_CAPACITY;
    g_network_events[index].type = type;
    (void)snprintf(g_network_events[index].payload,
                   sizeof(g_network_events[index].payload), "%s",
                   payload != NULL ? payload : "");
    ++g_network_event_count;
    pthread_mutex_unlock(&g_network_event_mutex);
}

static bool network_event_pop(NetworkEvent *event) {
    if (event == NULL) {
        return false;
    }
    pthread_mutex_lock(&g_network_event_mutex);
    if (g_network_event_count == 0u) {
        pthread_mutex_unlock(&g_network_event_mutex);
        return false;
    }
    *event = g_network_events[g_network_event_head];
    g_network_event_head = (g_network_event_head + 1u) % NETWORK_QUEUE_CAPACITY;
    --g_network_event_count;
    pthread_mutex_unlock(&g_network_event_mutex);
    return true;
}

static JNIEnv *attach_java_thread(AppState *state, bool *attached) {
    if (state == NULL || state->app == NULL || state->app->activity == NULL ||
        attached == NULL) {
        return NULL;
    }
    JavaVM *virtual_machine = state->app->activity->vm;
    if (virtual_machine == NULL) {
        return NULL;
    }
    JNIEnv *environment = NULL;
    const jint get_environment = (*virtual_machine)->GetEnv(
        virtual_machine, (void **)&environment, JNI_VERSION_1_6);
    if (get_environment == JNI_OK) {
        *attached = false;
        return environment;
    }
    if (get_environment != JNI_EDETACHED ||
        (*virtual_machine)->AttachCurrentThread(virtual_machine,
                                                &environment, NULL) != JNI_OK) {
        return NULL;
    }
    *attached = true;
    return environment;
}

static jclass find_network_bridge(JNIEnv *environment, jobject activity_object) {
    if (environment == NULL || activity_object == NULL) {
        return NULL;
    }
    jclass activity_class = (*environment)->GetObjectClass(environment,
                                                           activity_object);
    if (activity_class == NULL) {
        return NULL;
    }
    jmethodID get_loader = (*environment)->GetMethodID(
        environment, activity_class, "getClassLoader", "()Ljava/lang/ClassLoader;");
    if (get_loader == NULL) {
        (*environment)->DeleteLocalRef(environment, activity_class);
        return NULL;
    }
    jobject class_loader = (*environment)->CallObjectMethod(
        environment, activity_object, get_loader);
    (*environment)->DeleteLocalRef(environment, activity_class);
    if ((*environment)->ExceptionCheck(environment) == JNI_TRUE ||
        class_loader == NULL) {
        (*environment)->ExceptionClear(environment);
        return NULL;
    }

    jclass class_loader_class = (*environment)->FindClass(
        environment, "java/lang/ClassLoader");
    if (class_loader_class == NULL) {
        (*environment)->DeleteLocalRef(environment, class_loader);
        (*environment)->ExceptionClear(environment);
        return NULL;
    }
    jmethodID load_class = (*environment)->GetMethodID(
        environment, class_loader_class, "loadClass",
        "(Ljava/lang/String;)Ljava/lang/Class;");
    (*environment)->DeleteLocalRef(environment, class_loader_class);
    if (load_class == NULL) {
        (*environment)->DeleteLocalRef(environment, class_loader);
        return NULL;
    }
    jstring class_name = (*environment)->NewStringUTF(
        environment, "com.ultrahacker.kightforge.NetworkBridge");
    if (class_name == NULL) {
        (*environment)->DeleteLocalRef(environment, class_loader);
        return NULL;
    }
    jobject bridge_object = (*environment)->CallObjectMethod(
        environment, class_loader, load_class, class_name);
    (*environment)->DeleteLocalRef(environment, class_name);
    (*environment)->DeleteLocalRef(environment, class_loader);
    if ((*environment)->ExceptionCheck(environment) == JNI_TRUE ||
        bridge_object == NULL) {
        (*environment)->ExceptionClear(environment);
        return NULL;
    }
    return (jclass)bridge_object;
}

static bool bridge_initialize(AppState *state, const char *server_url) {
    bool attached = false;
    JNIEnv *environment = attach_java_thread(state, &attached);
    if (environment == NULL) {
        return false;
    }
    state->jni_environment = environment;
    state->jni_thread_attached = attached;

    jclass local_bridge = find_network_bridge(environment,
                                               state->app->activity->clazz);
    if (local_bridge == NULL) {
        return false;
    }
    state->network_bridge_class = (jclass)(*environment)->NewGlobalRef(
        environment, local_bridge);
    (*environment)->DeleteLocalRef(environment, local_bridge);
    if (state->network_bridge_class == NULL) {
        return false;
    }
    state->poll_event_method = (*environment)->GetStaticMethodID(
        environment, state->network_bridge_class, "pollEvent",
        "()Ljava/lang/String;");
    jmethodID initialize_method = (*environment)->GetStaticMethodID(
        environment, state->network_bridge_class, "initialize",
        "(Landroid/app/Activity;Ljava/lang/String;)V");
    jstring url = (*environment)->NewStringUTF(
        environment, server_url != NULL ? server_url : "");
    if (state->poll_event_method == NULL || initialize_method == NULL ||
        url == NULL) {
        if ((*environment)->ExceptionCheck(environment) == JNI_TRUE) {
            (*environment)->ExceptionClear(environment);
        }
        if (url != NULL) {
            (*environment)->DeleteLocalRef(environment, url);
        }
        return false;
    }
    (*environment)->CallStaticVoidMethod(environment, state->network_bridge_class,
        initialize_method, state->app->activity->clazz, url);
    (*environment)->DeleteLocalRef(environment, url);
    const bool success = (*environment)->ExceptionCheck(environment) != JNI_TRUE;
    if (!success) {
        (*environment)->ExceptionClear(environment);
    }
    return success;
}

static void bridge_poll_java_events(AppState *state) {
    if (state == NULL || state->jni_environment == NULL ||
        state->network_bridge_class == NULL || state->poll_event_method == NULL) {
        return;
    }
    JNIEnv *environment = state->jni_environment;
    for (size_t i = 0u; i < NETWORK_QUEUE_CAPACITY; ++i) {
        jstring event_string = (jstring)(*environment)->CallStaticObjectMethod(
            environment, state->network_bridge_class, state->poll_event_method);
        if ((*environment)->ExceptionCheck(environment) == JNI_TRUE) {
            (*environment)->ExceptionClear(environment);
            break;
        }
        if (event_string == NULL) {
            break;
        }
        const char *event_text = (*environment)->GetStringUTFChars(
            environment, event_string, NULL);
        if (event_text != NULL) {
            char *separator = strchr((char *)event_text, '|');
            if (separator != NULL) {
                char type_text[16];
                const size_t type_length = (size_t)(separator - event_text);
                if (type_length > 0u && type_length < sizeof(type_text)) {
                    memcpy(type_text, event_text, type_length);
                    type_text[type_length] = '\0';
                    char *end = NULL;
                    const long type = strtol(type_text, &end, 10);
                    if (end != type_text && *end == '\0' &&
                        type >= NETWORK_EVENT_SERVER_URL &&
                        type <= NETWORK_EVENT_INFO) {
                        network_event_push((int)type, separator + 1);
                    }
                }
            }
            (*environment)->ReleaseStringUTFChars(environment,
                                                  event_string, event_text);
        }
        (*environment)->DeleteLocalRef(environment, event_string);
    }
}

static void bridge_cleanup(AppState *state) {
    if (state == NULL || state->jni_environment == NULL) {
        return;
    }
    if (state->network_bridge_class != NULL) {
        (*state->jni_environment)->DeleteGlobalRef(state->jni_environment,
                                                    state->network_bridge_class);
        state->network_bridge_class = NULL;
    }
    state->poll_event_method = NULL;
    if (state->jni_thread_attached && state->app != NULL &&
        state->app->activity != NULL && state->app->activity->vm != NULL) {
        (void)(*state->app->activity->vm)->DetachCurrentThread(
            state->app->activity->vm);
    }
    state->jni_environment = NULL;
    state->jni_thread_attached = false;
}

static bool bridge_call_no_args(AppState *state, const char *method_name) {
    if (state == NULL || state->jni_environment == NULL ||
        state->network_bridge_class == NULL) {
        return false;
    }
    JNIEnv *environment = state->jni_environment;
    jmethodID method = (*environment)->GetStaticMethodID(
        environment, state->network_bridge_class, method_name, "()V");
    if (method == NULL) {
        if ((*environment)->ExceptionCheck(environment) == JNI_TRUE) {
            (*environment)->ExceptionClear(environment);
        }
        return false;
    }
    (*environment)->CallStaticVoidMethod(environment, state->network_bridge_class,
                                         method);
    const bool success = (*environment)->ExceptionCheck(environment) != JNI_TRUE;
    if (!success) {
        (*environment)->ExceptionClear(environment);
    }
    return success;
}

static bool bridge_call_string(AppState *state, const char *method_name,
                               const char *value) {
    if (state == NULL || state->jni_environment == NULL ||
        state->network_bridge_class == NULL) {
        return false;
    }
    JNIEnv *environment = state->jni_environment;
    jmethodID method = (*environment)->GetStaticMethodID(
        environment, state->network_bridge_class, method_name,
        "(Ljava/lang/String;)V");
    jstring argument = (*environment)->NewStringUTF(
        environment, value != NULL ? value : "");
    if (method == NULL || argument == NULL) {
        if ((*environment)->ExceptionCheck(environment) == JNI_TRUE) {
            (*environment)->ExceptionClear(environment);
        }
        if (argument != NULL) {
            (*environment)->DeleteLocalRef(environment, argument);
        }
        return false;
    }
    (*environment)->CallStaticVoidMethod(environment, state->network_bridge_class,
                                         method, argument);
    const bool success = (*environment)->ExceptionCheck(environment) != JNI_TRUE;
    if (!success) {
        (*environment)->ExceptionClear(environment);
    }
    (*environment)->DeleteLocalRef(environment, argument);
    return success;
}

static bool bridge_send_move(AppState *state, const ChessMove *move) {
    if (state == NULL || state->jni_environment == NULL ||
        state->network_bridge_class == NULL || move == NULL) {
        return false;
    }
    JNIEnv *environment = state->jni_environment;
    jmethodID method = (*environment)->GetStaticMethodID(
        environment, state->network_bridge_class, "sendMove", "(III)V");
    if (method == NULL) {
        if ((*environment)->ExceptionCheck(environment) == JNI_TRUE) {
            (*environment)->ExceptionClear(environment);
        }
        return false;
    }
    (*environment)->CallStaticVoidMethod(environment, state->network_bridge_class,
        method, (jint)move->from, (jint)move->to, (jint)move->promotion);
    const bool success = (*environment)->ExceptionCheck(environment) != JNI_TRUE;
    if (!success) {
        (*environment)->ExceptionClear(environment);
    }
    return success;
}

static void clear_selection(GameSession *game) {
    game->selected_square = -1;
    game->selected_move_count = 0u;
    game->pending_from = -1;
    game->pending_to = -1;
    game->pending_promotion = false;
}

static void reset_to_online_lobby(GameSession *game) {
    if (game == NULL) {
        return;
    }
    const bool keep_flipped = game->flipped;
    char saved_url[VIEW_SERVER_URL_CAPACITY];
    (void)snprintf(saved_url, sizeof(saved_url), "%s", game->server_url);
    memset(game, 0, sizeof(*game));
    game->flipped = keep_flipped;
    game->online_state = ONLINE_LOBBY;
    game->selected_square = -1;
    game->pending_from = -1;
    game->pending_to = -1;
    game->last_from = -1;
    game->last_to = -1;
    game->local_side = 0;
    (void)snprintf(game->server_url, sizeof(game->server_url), "%s", saved_url);
    (void)snprintf(game->message, sizeof(game->message), "%s",
                   saved_url[0] == '\0'
                       ? "SET HTTPS SERVER URL" : "READY FOR ONLINE PLAY");
    chess_position_init(&game->position);
    game->status = CHESS_STATUS_PLAYING;
}

static void begin_online_request(GameSession *game, const char *message) {
    const bool keep_flipped = game->flipped;
    char saved_url[VIEW_SERVER_URL_CAPACITY];
    (void)snprintf(saved_url, sizeof(saved_url), "%s", game->server_url);
    memset(game, 0, sizeof(*game));
    game->flipped = keep_flipped;
    game->online_state = ONLINE_CONNECTING;
    game->selected_square = -1;
    game->pending_from = -1;
    game->pending_to = -1;
    game->last_from = -1;
    game->last_to = -1;
    (void)snprintf(game->server_url, sizeof(game->server_url), "%s", saved_url);
    (void)snprintf(game->message, sizeof(game->message), "%s",
                   message != NULL ? message : "CONTACTING SERVER");
    chess_position_init(&game->position);
    game->status = CHESS_STATUS_PLAYING;
}

static bool parse_integer_field(const char *text, int minimum, int maximum,
                                int *value) {
    if (text == NULL || *text == '\0' || value == NULL) {
        return false;
    }
    char *end = NULL;
    const long parsed = strtol(text, &end, 10);
    if (end == text || *end != '\0' || parsed < minimum || parsed > maximum) {
        return false;
    }
    *value = (int)parsed;
    return true;
}

static bool parse_u64_field(const char *text, uint64_t *value) {
    if (text == NULL || *text == '\0' || value == NULL || *text == '-') {
        return false;
    }
    char *end = NULL;
    const unsigned long long parsed = strtoull(text, &end, 10);
    if (end == text || *end != '\0') {
        return false;
    }
    *value = (uint64_t)parsed;
    return true;
}

static int parse_piece_character(char character) {
    int side = CHESS_WHITE;
    if (character >= 'a' && character <= 'z') {
        side = CHESS_BLACK;
        character = (char)(character - 'a' + 'A');
    }
    switch (character) {
        case '.': return CHESS_EMPTY;
        case 'P': return side * CHESS_PAWN;
        case 'N': return side * CHESS_KNIGHT;
        case 'B': return side * CHESS_BISHOP;
        case 'R': return side * CHESS_ROOK;
        case 'Q': return side * CHESS_QUEEN;
        case 'K': return side * CHESS_KING;
        default: return 99;
    }
}

static bool parse_state_message(const char *message,
                                ChessPosition *position,
                                uint64_t *sequence,
                                int *local_side,
                                int *result,
                                int *last_from,
                                int *last_to,
                                char *room_code,
                                size_t room_code_capacity,
                                char *phase,
                                size_t phase_capacity) {
    if (message == NULL || position == NULL || sequence == NULL ||
        local_side == NULL || result == NULL || last_from == NULL ||
        last_to == NULL || room_code == NULL || room_code_capacity == 0u ||
        phase == NULL || phase_capacity == 0u) {
        return false;
    }
    char buffer[NETWORK_PAYLOAD_CAPACITY];
    (void)snprintf(buffer, sizeof(buffer), "%s", message);
    char *fields[14];
    size_t field_count = 0u;
    char *cursor = buffer;
    while (field_count < 14u) {
        fields[field_count++] = cursor;
        char *separator = strchr(cursor, '|');
        if (separator == NULL) {
            break;
        }
        *separator = '\0';
        cursor = separator + 1;
    }
    if (field_count != 14u || strchr(fields[13], '|') != NULL ||
        strcmp(fields[0], "STATE") != 0 || strlen(fields[8]) != CHESS_BOARD_SQUARES ||
        strlen(fields[9]) >= room_code_capacity || strlen(fields[2]) >= phase_capacity) {
        return false;
    }

    int side_to_move = 0;
    int castling = 0;
    int ep_square = 0;
    int halfmove = 0;
    int fullmove = 0;
    int parsed_local_side = 0;
    int parsed_result = 0;
    int parsed_last_from = 0;
    int parsed_last_to = 0;
    if (!parse_u64_field(fields[1], sequence) ||
        !parse_integer_field(fields[3], CHESS_BLACK, CHESS_WHITE, &side_to_move) ||
        (side_to_move != CHESS_WHITE && side_to_move != CHESS_BLACK) ||
        !parse_integer_field(fields[4], 0, 15, &castling) ||
        !parse_integer_field(fields[5], -1, 63, &ep_square) ||
        !parse_integer_field(fields[6], 0, UINT16_MAX, &halfmove) ||
        !parse_integer_field(fields[7], 1, UINT16_MAX, &fullmove) ||
        !parse_integer_field(fields[10], CHESS_BLACK, CHESS_WHITE,
                             &parsed_local_side) ||
        (parsed_local_side != CHESS_WHITE && parsed_local_side != CHESS_BLACK) ||
        !parse_integer_field(fields[11], -1, 2, &parsed_result) ||
        !parse_integer_field(fields[12], -1, 63, &parsed_last_from) ||
        !parse_integer_field(fields[13], -1, 63, &parsed_last_to)) {
        return false;
    }

    memset(position, 0, sizeof(*position));
    int white_kings = 0;
    int black_kings = 0;
    for (int square = 0; square < CHESS_BOARD_SQUARES; ++square) {
        const int piece = parse_piece_character(fields[8][square]);
        if (piece == 99) {
            return false;
        }
        position->board[square] = (int8_t)piece;
        if (piece == CHESS_KING) {
            ++white_kings;
        } else if (piece == -CHESS_KING) {
            ++black_kings;
        }
    }
    if (white_kings != 1 || black_kings != 1) {
        return false;
    }
    position->side_to_move = (int8_t)side_to_move;
    position->castling_rights = (uint8_t)castling;
    position->en_passant_square = (int8_t)ep_square;
    position->halfmove_clock = (uint16_t)halfmove;
    position->fullmove_number = (uint16_t)fullmove;
    *local_side = parsed_local_side;
    *result = parsed_result;
    *last_from = parsed_last_from;
    *last_to = parsed_last_to;
    (void)snprintf(room_code, room_code_capacity, "%s", fields[9]);
    (void)snprintf(phase, phase_capacity, "%s", fields[2]);
    return true;
}

static void apply_server_state(GameSession *game, const char *message) {
    ChessPosition position;
    uint64_t sequence = 0u;
    int local_side = 0;
    int result = 0;
    int last_from = -1;
    int last_to = -1;
    char room_code[VIEW_ROOM_CODE_CAPACITY];
    char phase[16];
    if (!parse_state_message(message, &position, &sequence,
                             &local_side, &result, &last_from, &last_to,
                             room_code, sizeof(room_code), phase, sizeof(phase))) {
        (void)snprintf(game->message, sizeof(game->message), "%s",
                       "INVALID SERVER STATE");
        if (game->online_state == ONLINE_CONNECTING) {
            game->online_state = ONLINE_ERROR;
        }
        return;
    }
    if (sequence < game->server_sequence && game->room_code[0] != '\0' &&
        strcmp(room_code, game->room_code) == 0) {
        return;
    }

    const uint64_t old_sequence = game->server_sequence;
    game->position = position;
    game->server_sequence = sequence;
    game->local_side = local_side;
    game->result = result;
    game->last_from = last_from;
    game->last_to = last_to;
    (void)snprintf(game->room_code, sizeof(game->room_code), "%s", room_code);
    game->status = chess_position_status(&game->position);
    game->repetition_draw = result == 2 &&
        game->status != CHESS_STATUS_STALEMATE &&
        game->status != CHESS_STATUS_DRAW_FIFTY_MOVE &&
        game->status != CHESS_STATUS_DRAW_MATERIAL;
    if (game->move_pending && sequence > game->pending_sequence) {
        game->move_pending = false;
    }

    if (strcmp(phase, "WAITING") == 0) {
        game->online_state = ONLINE_WAITING;
        (void)snprintf(game->message, sizeof(game->message), "%s",
                       "SHARE YOUR ROOM CODE");
    } else if (strcmp(phase, "ACTIVE") == 0) {
        game->online_state = ONLINE_ACTIVE;
        if (sequence > old_sequence) {
            game->message[0] = '\0';
        }
    } else if (strcmp(phase, "FINISHED") == 0 ||
               strcmp(phase, "ABANDONED") == 0) {
        game->online_state = ONLINE_FINISHED;
        game->move_pending = false;
        (void)snprintf(game->message, sizeof(game->message), "%s",
                       "ONLINE GAME FINISHED");
    } else {
        game->online_state = ONLINE_ERROR;
        (void)snprintf(game->message, sizeof(game->message), "%s",
                       "UNKNOWN SERVER GAME STATE");
    }
    clear_selection(game);
}

static void handle_network_events(AppState *state) {
    NetworkEvent event;
    while (network_event_pop(&event)) {
        switch (event.type) {
            case NETWORK_EVENT_SERVER_URL:
                (void)snprintf(state->game.server_url,
                               sizeof(state->game.server_url), "%s", event.payload);
                break;
            case NETWORK_EVENT_STATE:
                apply_server_state(&state->game, event.payload);
                break;
            case NETWORK_EVENT_ERROR:
                (void)snprintf(state->game.message, sizeof(state->game.message),
                               "%s", event.payload);
                state->game.move_pending = false;
                if (state->game.online_state == ONLINE_CONNECTING ||
                    state->game.online_state == ONLINE_LOBBY) {
                    state->game.online_state = ONLINE_ERROR;
                }
                break;
            case NETWORK_EVENT_JOIN_CODE:
                begin_online_request(&state->game, "JOINING PRIVATE ROOM");
                if (!bridge_call_string(state, "joinRoom", event.payload)) {
                    state->game.online_state = ONLINE_ERROR;
                    (void)snprintf(state->game.message,
                                   sizeof(state->game.message), "%s",
                                   "NETWORK BRIDGE ERROR");
                }
                break;
            case NETWORK_EVENT_INFO:
                if (state->game.online_state == ONLINE_CONNECTING ||
                    state->game.online_state == ONLINE_ERROR ||
                    state->game.online_state == ONLINE_LOBBY) {
                    (void)snprintf(state->game.message,
                                   sizeof(state->game.message), "%s", event.payload);
                }
                break;
            default:
                break;
        }
    }
}

static void select_piece(GameSession *game, int square) {
    clear_selection(game);
    if (square < 0 || square >= CHESS_BOARD_SQUARES) {
        return;
    }
    const int piece = game->position.board[square];
    if (piece == CHESS_EMPTY ||
        (piece > 0 ? CHESS_WHITE : CHESS_BLACK) != game->position.side_to_move) {
        return;
    }

    ChessMove legal_moves[CHESS_MAX_MOVES];
    const int legal_count = chess_generate_legal_moves(
        &game->position, legal_moves, CHESS_MAX_MOVES);
    for (int i = 0; i < legal_count; ++i) {
        if (legal_moves[i].from == (uint8_t)square &&
            game->selected_move_count < CHESS_MAX_MOVES) {
            game->selected_moves[game->selected_move_count++] = legal_moves[i];
        }
    }
    if (game->selected_move_count > 0u) {
        game->selected_square = square;
    } else {
        clear_selection(game);
    }
}

static bool send_move(AppState *state, ChessMove move) {
    GameSession *game = &state->game;
    if (game->online_state != ONLINE_ACTIVE || game->move_pending ||
        game->position.side_to_move != game->local_side) {
        return false;
    }
    game->pending_sequence = game->server_sequence;
    game->move_pending = true;
    clear_selection(game);
    (void)snprintf(game->message, sizeof(game->message), "%s",
                   "WAITING FOR SERVER");
    if (!bridge_send_move(state, &move)) {
        game->move_pending = false;
        (void)snprintf(game->message, sizeof(game->message), "%s",
                       "NETWORK BRIDGE ERROR");
        return false;
    }
    return true;
}

static bool play_selected_destination(AppState *state, int square) {
    GameSession *game = &state->game;
    const ChessMove *chosen = NULL;
    int promotion_candidates = 0;
    for (size_t i = 0; i < game->selected_move_count; ++i) {
        const ChessMove *move = &game->selected_moves[i];
        if ((int)move->to == square) {
            if ((move->flags & CHESS_MOVE_PROMOTION) != 0u) {
                ++promotion_candidates;
            } else {
                chosen = move;
            }
        }
    }
    if (promotion_candidates > 0) {
        game->pending_from = game->selected_square;
        game->pending_to = square;
        game->pending_promotion = true;
        return true;
    }
    return chosen != NULL && send_move(state, *chosen);
}

static void handle_board_tap(AppState *state, int square) {
    GameSession *game = &state->game;
    if (square < 0 || square >= CHESS_BOARD_SQUARES ||
        game->online_state != ONLINE_ACTIVE || game->move_pending ||
        game->pending_promotion || game->position.side_to_move != game->local_side) {
        return;
    }
    if (game->selected_square < 0) {
        select_piece(game, square);
        return;
    }
    if (square == game->selected_square) {
        clear_selection(game);
        return;
    }
    if (play_selected_destination(state, square)) {
        return;
    }

    const int piece = game->position.board[square];
    if (piece != CHESS_EMPTY &&
        (piece > 0 ? CHESS_WHITE : CHESS_BLACK) == game->position.side_to_move) {
        select_piece(game, square);
    } else {
        clear_selection(game);
    }
}

static void handle_promotion(AppState *state, int promotion_type) {
    GameSession *game = &state->game;
    if (!game->pending_promotion || game->online_state != ONLINE_ACTIVE) {
        return;
    }
    for (size_t i = 0; i < game->selected_move_count; ++i) {
        const ChessMove candidate = game->selected_moves[i];
        if ((int)candidate.from == game->pending_from &&
            (int)candidate.to == game->pending_to &&
            candidate.promotion == promotion_type) {
            (void)send_move(state, candidate);
            return;
        }
    }
    clear_selection(game);
}

static void handle_view_tap(AppState *state, ViewTap tap) {
    GameSession *game = &state->game;
    switch (tap) {
        case VIEW_TAP_CREATE_ROOM:
            begin_online_request(game, "CREATING PRIVATE ROOM");
            if (!bridge_call_no_args(state, "createRoom")) {
                game->online_state = ONLINE_ERROR;
                (void)snprintf(game->message, sizeof(game->message), "%s",
                               "NETWORK BRIDGE ERROR");
            }
            break;
        case VIEW_TAP_JOIN_ROOM:
            if (!bridge_call_no_args(state, "promptJoinCode")) {
                (void)snprintf(game->message, sizeof(game->message), "%s",
                               "NETWORK BRIDGE ERROR");
            }
            break;
        case VIEW_TAP_QUICK_MATCH:
            begin_online_request(game, "FINDING AN OPPONENT");
            if (!bridge_call_no_args(state, "quickMatch")) {
                game->online_state = ONLINE_ERROR;
                (void)snprintf(game->message, sizeof(game->message), "%s",
                               "NETWORK BRIDGE ERROR");
            }
            break;
        case VIEW_TAP_SERVER_SETTINGS:
            if (!bridge_call_no_args(state, "promptServerUrl")) {
                (void)snprintf(game->message, sizeof(game->message), "%s",
                               "NETWORK BRIDGE ERROR");
            }
            break;
        case VIEW_TAP_CANCEL_SESSION:
        case VIEW_TAP_LEAVE_SESSION:
            (void)bridge_call_no_args(state, "leaveRoom");
            reset_to_online_lobby(game);
            break;
        case VIEW_TAP_FLIP:
            game->flipped = !game->flipped;
            break;
        case VIEW_TAP_SYNC:
            (void)bridge_call_no_args(state, "syncNow");
            break;
        case VIEW_TAP_PROMOTE_QUEEN:
            handle_promotion(state, CHESS_QUEEN);
            break;
        case VIEW_TAP_PROMOTE_ROOK:
            handle_promotion(state, CHESS_ROOK);
            break;
        case VIEW_TAP_PROMOTE_BISHOP:
            handle_promotion(state, CHESS_BISHOP);
            break;
        case VIEW_TAP_PROMOTE_KNIGHT:
            handle_promotion(state, CHESS_KNIGHT);
            break;
        case VIEW_TAP_NONE:
        default:
            break;
    }
}

static GameViewState make_view_state(const GameSession *game) {
    GameViewState state;
    memset(&state, 0, sizeof(state));
    state.position = &game->position;
    state.legal_moves = game->selected_moves;
    state.legal_move_count = game->selected_move_count;
    state.selected_square = game->selected_square;
    state.last_from = game->last_from;
    state.last_to = game->last_to;
    state.local_side = game->local_side;
    state.result = game->result;
    state.online_state = game->online_state;
    state.flipped = game->flipped;
    state.pending_promotion = game->pending_promotion;
    state.move_pending = game->move_pending;
    state.repetition_draw = game->repetition_draw;
    state.status = game->status;
    (void)snprintf(state.room_code, sizeof(state.room_code), "%s", game->room_code);
    (void)snprintf(state.message, sizeof(state.message), "%s", game->message);
    (void)snprintf(state.server_url, sizeof(state.server_url), "%s", game->server_url);
    return state;
}

static void destroy_display(AppState *state) {
    if (state == NULL) {
        return;
    }
    if (state->display != EGL_NO_DISPLAY) {
        if (state->context != EGL_NO_CONTEXT) {
            (void)eglMakeCurrent(state->display, EGL_NO_SURFACE,
                                 EGL_NO_SURFACE, EGL_NO_CONTEXT);
        }
        if (state->renderer_ready) {
            view_destroy();
            state->renderer_ready = false;
        }
        if (state->surface != EGL_NO_SURFACE) {
            (void)eglDestroySurface(state->display, state->surface);
            state->surface = EGL_NO_SURFACE;
        }
        if (state->context != EGL_NO_CONTEXT) {
            (void)eglDestroyContext(state->display, state->context);
            state->context = EGL_NO_CONTEXT;
        }
        (void)eglTerminate(state->display);
        state->display = EGL_NO_DISPLAY;
    }
    state->width = 0;
    state->height = 0;
}

static bool create_display(AppState *state) {
    if (state == NULL || state->app == NULL || state->app->window == NULL) {
        return false;
    }
    destroy_display(state);

    state->display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (state->display == EGL_NO_DISPLAY) {
        LOG_ERROR("Could not get an EGL display (0x%x)", eglGetError());
        return false;
    }
    EGLint major = 0;
    EGLint minor = 0;
    if (eglInitialize(state->display, &major, &minor) != EGL_TRUE) {
        LOG_ERROR("EGL initialization failed (0x%x)", eglGetError());
        destroy_display(state);
        return false;
    }

    const EGLint config_attributes[] = {
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_DEPTH_SIZE, 16,
        EGL_NONE
    };
    EGLint config_count = 0;
    if (eglChooseConfig(state->display, config_attributes, &state->config,
                        1, &config_count) != EGL_TRUE || config_count < 1) {
        LOG_ERROR("No compatible EGL config (0x%x)", eglGetError());
        destroy_display(state);
        return false;
    }

    EGLint native_visual_id = 0;
    if (eglGetConfigAttrib(state->display, state->config,
                           EGL_NATIVE_VISUAL_ID, &native_visual_id) != EGL_TRUE) {
        LOG_ERROR("Could not query EGL visual format (0x%x)", eglGetError());
        destroy_display(state);
        return false;
    }
    if (ANativeWindow_setBuffersGeometry(state->app->window, 0, 0,
                                         native_visual_id) != 0) {
        LOG_ERROR("Could not set native window buffer geometry");
        destroy_display(state);
        return false;
    }

    state->surface = eglCreateWindowSurface(state->display, state->config,
                                             state->app->window, NULL);
    if (state->surface == EGL_NO_SURFACE) {
        LOG_ERROR("Could not create EGL surface (0x%x)", eglGetError());
        destroy_display(state);
        return false;
    }
    const EGLint context_attributes[] = {
        EGL_CONTEXT_CLIENT_VERSION, 2,
        EGL_NONE
    };
    state->context = eglCreateContext(state->display, state->config,
                                       EGL_NO_CONTEXT, context_attributes);
    if (state->context == EGL_NO_CONTEXT) {
        LOG_ERROR("Could not create GLES2 context (0x%x)", eglGetError());
        destroy_display(state);
        return false;
    }
    if (eglMakeCurrent(state->display, state->surface, state->surface,
                       state->context) != EGL_TRUE) {
        LOG_ERROR("Could not activate EGL context (0x%x)", eglGetError());
        destroy_display(state);
        return false;
    }
    (void)eglSwapInterval(state->display, 1);

    state->width = ANativeWindow_getWidth(state->app->window);
    state->height = ANativeWindow_getHeight(state->app->window);
    if (!view_initialize()) {
        LOG_ERROR("Could not initialize the GLES renderer");
        destroy_display(state);
        return false;
    }
    state->renderer_ready = true;
    LOG_INFO("EGL %d.%d / GLES2 ready at %d x %d",
             (int)major, (int)minor, state->width, state->height);
    return true;
}

static void handle_app_command(struct android_app *app, int32_t command) {
    if (app == NULL || app->userData == NULL) {
        return;
    }
    AppState *state = (AppState *)app->userData;
    switch (command) {
        case APP_CMD_INIT_WINDOW:
            if (app->window != NULL) {
                state->animating = create_display(state);
            }
            break;
        case APP_CMD_TERM_WINDOW:
            state->animating = false;
            destroy_display(state);
            break;
        case APP_CMD_WINDOW_RESIZED:
        case APP_CMD_CONTENT_RECT_CHANGED:
            if (app->window != NULL && state->display != EGL_NO_DISPLAY) {
                state->width = ANativeWindow_getWidth(app->window);
                state->height = ANativeWindow_getHeight(app->window);
            }
            break;
        case APP_CMD_GAINED_FOCUS:
            state->animating = state->display != EGL_NO_DISPLAY;
            break;
        case APP_CMD_LOST_FOCUS:
            state->animating = false;
            break;
        default:
            break;
    }
}

static int32_t handle_input(struct android_app *app, AInputEvent *event) {
    if (app == NULL || app->userData == NULL || event == NULL ||
        AInputEvent_getType(event) != AINPUT_EVENT_TYPE_MOTION) {
        return 0;
    }
    const int32_t action = AMotionEvent_getAction(event);
    if ((action & AMOTION_EVENT_ACTION_MASK) != AMOTION_EVENT_ACTION_UP ||
        AMotionEvent_getPointerCount(event) < 1) {
        return 1;
    }

    AppState *state = (AppState *)app->userData;
    if (state->width <= 0 || state->height <= 0) {
        return 1;
    }
    const float x = AMotionEvent_getX(event, 0);
    const float y = AMotionEvent_getY(event, 0);
    const ViewTap tap = view_hit_test(x, y, state->width, state->height,
                                      state->game.pending_promotion,
                                      state->game.online_state);
    if (tap != VIEW_TAP_NONE) {
        handle_view_tap(state, tap);
        return 1;
    }
    const int square = view_pick_square(x, y, state->width, state->height,
                                        state->game.flipped);
    if (square >= 0) {
        handle_board_tap(state, square);
    }
    return 1;
}

void android_main(struct android_app *app) {
    if (app == NULL) {
        return;
    }
    app_dummy();
    AppState state;
    memset(&state, 0, sizeof(state));
    state.app = app;
    state.display = EGL_NO_DISPLAY;
    state.surface = EGL_NO_SURFACE;
    state.context = EGL_NO_CONTEXT;
    state.config = NULL;
    reset_to_online_lobby(&state.game);

    app->userData = &state;
    app->onAppCmd = handle_app_command;
    app->onInputEvent = handle_input;
    if (!bridge_initialize(&state, KNIGHTFORGE_API_URL)) {
        LOG_ERROR("Could not initialize the HTTPS bridge");
        (void)snprintf(state.game.message, sizeof(state.game.message), "%s",
                       "NETWORK BRIDGE ERROR");
    }

    while (true) {
        int events = 0;
        struct android_poll_source *source = NULL;
        const int timeout = state.animating ? 0 : -1;
        const int poll_result = ALooper_pollAll(timeout, NULL, &events,
                                                (void **)&source);
        if (poll_result >= 0 && source != NULL) {
            source->process(app, source);
        }
        if (app->destroyRequested != 0) {
            break;
        }

        bridge_poll_java_events(&state);
        handle_network_events(&state);
        if (state.animating && state.display != EGL_NO_DISPLAY &&
            state.surface != EGL_NO_SURFACE && state.renderer_ready) {
            if (state.app->window != NULL) {
                state.width = ANativeWindow_getWidth(state.app->window);
                state.height = ANativeWindow_getHeight(state.app->window);
            }
            if (state.width > 0 && state.height > 0) {
                const GameViewState view_state = make_view_state(&state.game);
                view_render(&view_state, state.width, state.height);
                if (eglSwapBuffers(state.display, state.surface) != EGL_TRUE) {
                    const EGLint error = eglGetError();
                    if (error != EGL_BAD_SURFACE && error != EGL_CONTEXT_LOST) {
                        LOG_ERROR("eglSwapBuffers failed (0x%x)", (unsigned)error);
                    }
                    state.animating = false;
                }
            }
        }
    }
    state.animating = false;
    (void)bridge_call_no_args(&state, "shutdown");
    bridge_cleanup(&state);
    destroy_display(&state);
}
