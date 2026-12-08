#define _POSIX_C_SOURCE 200809L

#include "../app/src/main/cpp/chess_engine.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define SERVER_MAX_ROOMS 128
#define SERVER_MAX_PLY 512u
#define ROOM_CODE_LENGTH 8u
#define TOKEN_HEX_LENGTH 64u
#define REQUEST_HEADER_LIMIT 8192u
#define REQUEST_BODY_LIMIT 2048u
#define REQUEST_BUFFER_SIZE (REQUEST_HEADER_LIMIT + REQUEST_BODY_LIMIT + 1u)
#define MAX_WORKERS 64
#define ROOM_WAIT_SECONDS (15 * 60)
#define ROOM_FINISHED_SECONDS (60 * 60)
#define ROOM_ACTIVE_IDLE_SECONDS (24 * 60 * 60)

static const char ROOM_CODE_ALPHABET[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
static const char TOKEN_HEX_ALPHABET[] = "0123456789abcdef";

typedef enum {
    ROOM_FREE = 0,
    ROOM_WAITING,
    ROOM_ACTIVE,
    ROOM_FINISHED,
    ROOM_ABANDONED
} RoomPhase;

typedef struct {
    RoomPhase phase;
    bool is_public;
    char room_code[ROOM_CODE_LENGTH + 1u];
    char player_token[2][TOKEN_HEX_LENGTH + 1u];
    ChessPosition position;
    ChessPosition history[SERVER_MAX_PLY + 1u];
    size_t ply;
    uint64_t sequence;
    time_t created_at;
    time_t last_activity;
    int result;
    int last_from;
    int last_to;
} GameRoom;

typedef struct {
    char method[8];
    char target[256];
    char version[16];
    char body[REQUEST_BODY_LIMIT + 1u];
    size_t content_length;
} HttpRequest;

static GameRoom g_rooms[SERVER_MAX_ROOMS];
static pthread_mutex_t g_rooms_mutex = PTHREAD_MUTEX_INITIALIZER;
static sem_t g_worker_slots;
static unsigned g_join_attempts;
static time_t g_join_window_start;
static unsigned g_session_creation_attempts;
static time_t g_session_creation_window_start;

static bool send_all(int socket_fd, const char *data, size_t length) {
    size_t sent = 0u;
    while (sent < length) {
        const ssize_t result = send(socket_fd, data + sent, length - sent,
                                    MSG_NOSIGNAL);
        if (result < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (result == 0) {
            return false;
        }
        sent += (size_t)result;
    }
    return true;
}

static void send_response(int socket_fd, int status, const char *reason,
                          const char *body) {
    if (body == NULL) {
        body = "";
    }
    const size_t body_length = strlen(body);
    char headers[512];
    const int header_length = snprintf(
        headers, sizeof(headers),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: text/plain; charset=utf-8\r\n"
        "Content-Length: %zu\r\n"
        "Cache-Control: no-store\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "Connection: close\r\n\r\n",
        status, reason, body_length);
    if (header_length <= 0 || (size_t)header_length >= sizeof(headers)) {
        return;
    }
    (void)send_all(socket_fd, headers, (size_t)header_length);
    (void)send_all(socket_fd, body, body_length);
}

static bool read_http_request(int socket_fd, HttpRequest *request) {
    if (request == NULL) {
        return false;
    }
    char buffer[REQUEST_BUFFER_SIZE];
    size_t received = 0u;
    size_t header_end = 0u;
    size_t content_length = 0u;
    bool content_length_seen = false;
    bool header_complete = false;
    bool transfer_encoding_seen = false;

    memset(request, 0, sizeof(*request));
    while (received < sizeof(buffer) - 1u) {
        const ssize_t count = recv(socket_fd, buffer + received,
                                   sizeof(buffer) - 1u - received, 0);
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (count == 0) {
            return false;
        }
        received += (size_t)count;
        buffer[received] = '\0';

        if (!header_complete) {
            char *terminator = strstr(buffer, "\r\n\r\n");
            if (terminator == NULL) {
                if (received >= REQUEST_HEADER_LIMIT) {
                    return false;
                }
                continue;
            }
            header_end = (size_t)(terminator - buffer) + 4u;
            if (header_end > REQUEST_HEADER_LIMIT) {
                return false;
            }

            char *line_end = strstr(buffer, "\r\n");
            if (line_end == NULL || line_end >= terminator) {
                return false;
            }
            *line_end = '\0';
            if (sscanf(buffer, "%7s %255s %15s",
                       request->method, request->target, request->version) != 3) {
                return false;
            }
            if (strcmp(request->version, "HTTP/1.1") != 0 &&
                strcmp(request->version, "HTTP/1.0") != 0) {
                return false;
            }
            if (request->target[0] != '/') {
                return false;
            }

            char *line = line_end + 2;
            while (line < terminator) {
                char *next = strstr(line, "\r\n");
                if (next == NULL || next > terminator) {
                    return false;
                }
                *next = '\0';
                if (strncasecmp(line, "Content-Length:", 15u) == 0) {
                    if (content_length_seen) {
                        return false;
                    }
                    const char *value = line + 15;
                    while (*value == ' ' || *value == '\t') {
                        ++value;
                    }
                    if (*value == '\0') {
                        return false;
                    }
                    errno = 0;
                    char *end = NULL;
                    const unsigned long long parsed = strtoull(value, &end, 10);
                    if (errno != 0 || end == value || *end != '\0' ||
                        parsed > REQUEST_BODY_LIMIT) {
                        return false;
                    }
                    content_length = (size_t)parsed;
                    content_length_seen = true;
                } else if (strncasecmp(line, "Transfer-Encoding:", 18u) == 0) {
                    transfer_encoding_seen = true;
                }
                line = next + 2;
            }
            if (transfer_encoding_seen) {
                return false;
            }
            header_complete = true;
        }

        if (header_complete && received >= header_end + content_length) {
            break;
        }
        if (header_complete && received > header_end + REQUEST_BODY_LIMIT) {
            return false;
        }
    }

    if (!header_complete || received < header_end + content_length ||
        content_length > REQUEST_BODY_LIMIT) {
        return false;
    }
    request->content_length = content_length;
    if (content_length > 0u) {
        memcpy(request->body, buffer + header_end, content_length);
    }
    request->body[content_length] = '\0';
    return true;
}

static int hex_value(char character) {
    if (character >= '0' && character <= '9') {
        return character - '0';
    }
    if (character >= 'a' && character <= 'f') {
        return character - 'a' + 10;
    }
    if (character >= 'A' && character <= 'F') {
        return character - 'A' + 10;
    }
    return -1;
}

static bool decode_form_value(const char *source, size_t length,
                              char *destination, size_t capacity) {
    if (destination == NULL || capacity == 0u) {
        return false;
    }
    size_t output = 0u;
    for (size_t i = 0u; i < length; ++i) {
        char value = source[i];
        if (value == '+') {
            value = ' ';
        } else if (value == '%') {
            if (i + 2u >= length) {
                return false;
            }
            const int high = hex_value(source[i + 1u]);
            const int low = hex_value(source[i + 2u]);
            if (high < 0 || low < 0) {
                return false;
            }
            value = (char)((high << 4) | low);
            i += 2u;
        }
        if (value == '\0' || output + 1u >= capacity) {
            return false;
        }
        destination[output++] = value;
    }
    destination[output] = '\0';
    return true;
}

static bool get_form_field(const char *body, const char *wanted_key,
                           char *destination, size_t capacity) {
    if (body == NULL || wanted_key == NULL || destination == NULL || capacity == 0u) {
        return false;
    }
    const size_t wanted_length = strlen(wanted_key);
    const char *cursor = body;
    while (*cursor != '\0') {
        const char *field_end = strchr(cursor, '&');
        if (field_end == NULL) {
            field_end = cursor + strlen(cursor);
        }
        const char *equals = memchr(cursor, '=', (size_t)(field_end - cursor));
        if (equals != NULL && (size_t)(equals - cursor) == wanted_length &&
            memcmp(cursor, wanted_key, wanted_length) == 0) {
            return decode_form_value(equals + 1,
                                     (size_t)(field_end - equals - 1),
                                     destination, capacity);
        }
        cursor = *field_end == '&' ? field_end + 1 : field_end;
    }
    return false;
}

static bool parse_signed_integer(const char *text, int minimum, int maximum,
                                int *output) {
    if (text == NULL || *text == '\0' || output == NULL) {
        return false;
    }
    errno = 0;
    char *end = NULL;
    const long value = strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' ||
        value < minimum || value > maximum) {
        return false;
    }
    *output = (int)value;
    return true;
}

static bool parse_unsigned_64(const char *text, uint64_t *output) {
    if (text == NULL || *text == '\0' || output == NULL || *text == '-') {
        return false;
    }
    errno = 0;
    char *end = NULL;
    const unsigned long long value = strtoull(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0') {
        return false;
    }
    *output = (uint64_t)value;
    return true;
}

static bool valid_token(const char *token) {
    if (token == NULL || strlen(token) != TOKEN_HEX_LENGTH) {
        return false;
    }
    for (size_t i = 0u; i < TOKEN_HEX_LENGTH; ++i) {
        if (!isxdigit((unsigned char)token[i])) {
            return false;
        }
    }
    return true;
}

static bool valid_room_code(const char *code) {
    if (code == NULL || strlen(code) != ROOM_CODE_LENGTH) {
        return false;
    }
    for (size_t i = 0u; i < ROOM_CODE_LENGTH; ++i) {
        if (strchr(ROOM_CODE_ALPHABET, code[i]) == NULL) {
            return false;
        }
    }
    return true;
}

static bool secure_random_bytes(unsigned char *buffer, size_t length) {
    if (buffer == NULL) {
        return false;
    }
    const int random_fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (random_fd < 0) {
        return false;
    }
    size_t read_total = 0u;
    while (read_total < length) {
        const ssize_t count = read(random_fd, buffer + read_total,
                                   length - read_total);
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            (void)close(random_fd);
            return false;
        }
        if (count == 0) {
            (void)close(random_fd);
            return false;
        }
        read_total += (size_t)count;
    }
    (void)close(random_fd);
    return true;
}

static bool generate_token(char token[TOKEN_HEX_LENGTH + 1u]) {
    unsigned char random_bytes[TOKEN_HEX_LENGTH / 2u];
    if (!secure_random_bytes(random_bytes, sizeof(random_bytes))) {
        return false;
    }
    for (size_t i = 0u; i < sizeof(random_bytes); ++i) {
        token[i * 2u] = TOKEN_HEX_ALPHABET[random_bytes[i] >> 4u];
        token[i * 2u + 1u] = TOKEN_HEX_ALPHABET[random_bytes[i] & 0x0fu];
    }
    token[TOKEN_HEX_LENGTH] = '\0';
    return true;
}

static bool generate_room_code(char code[ROOM_CODE_LENGTH + 1u]) {
    unsigned char random_bytes[ROOM_CODE_LENGTH];
    const size_t alphabet_length = sizeof(ROOM_CODE_ALPHABET) - 1u;
    if (!secure_random_bytes(random_bytes, sizeof(random_bytes))) {
        return false;
    }
    for (size_t i = 0u; i < ROOM_CODE_LENGTH; ++i) {
        code[i] = ROOM_CODE_ALPHABET[random_bytes[i] % alphabet_length];
    }
    code[ROOM_CODE_LENGTH] = '\0';
    return true;
}

static const char *phase_name(RoomPhase phase) {
    switch (phase) {
        case ROOM_WAITING: return "WAITING";
        case ROOM_ACTIVE: return "ACTIVE";
        case ROOM_FINISHED: return "FINISHED";
        case ROOM_ABANDONED: return "ABANDONED";
        case ROOM_FREE:
        default: return "FREE";
    }
}

static void room_clear(GameRoom *room) {
    if (room != NULL) {
        memset(room, 0, sizeof(*room));
        room->last_from = -1;
        room->last_to = -1;
    }
}

static void prune_rooms_locked(time_t now) {
    for (size_t i = 0u; i < SERVER_MAX_ROOMS; ++i) {
        GameRoom *room = &g_rooms[i];
        if (room->phase == ROOM_FREE) {
            continue;
        }
        const double age = difftime(now, room->last_activity);
        if ((room->phase == ROOM_WAITING && age > ROOM_WAIT_SECONDS) ||
            (room->phase == ROOM_FINISHED && age > ROOM_FINISHED_SECONDS) ||
            (room->phase == ROOM_ABANDONED && age > ROOM_FINISHED_SECONDS) ||
            (room->phase == ROOM_ACTIVE && age > ROOM_ACTIVE_IDLE_SECONDS)) {
            room_clear(room);
        }
    }
}

static GameRoom *find_free_room_locked(void) {
    for (size_t i = 0u; i < SERVER_MAX_ROOMS; ++i) {
        if (g_rooms[i].phase == ROOM_FREE) {
            return &g_rooms[i];
        }
    }
    return NULL;
}

static GameRoom *find_room_by_code_locked(const char *code) {
    for (size_t i = 0u; i < SERVER_MAX_ROOMS; ++i) {
        if (g_rooms[i].phase != ROOM_FREE &&
            strcmp(g_rooms[i].room_code, code) == 0) {
            return &g_rooms[i];
        }
    }
    return NULL;
}

static GameRoom *find_room_by_token_locked(const char *token, int *seat_out) {
    for (size_t i = 0u; i < SERVER_MAX_ROOMS; ++i) {
        GameRoom *room = &g_rooms[i];
        if (room->phase == ROOM_FREE) {
            continue;
        }
        for (int seat = 0; seat < 2; ++seat) {
            if (room->player_token[seat][0] != '\0' &&
                strcmp(room->player_token[seat], token) == 0) {
                if (seat_out != NULL) {
                    *seat_out = seat;
                }
                return room;
            }
        }
    }
    return NULL;
}

static bool room_code_is_unique_locked(const char *code) {
    return find_room_by_code_locked(code) == NULL;
}

static bool token_is_unique_locked(const char *token) {
    int unused_seat = -1;
    return find_room_by_token_locked(token, &unused_seat) == NULL;
}

static bool initialize_room_locked(GameRoom *room, bool is_public,
                                   char token[TOKEN_HEX_LENGTH + 1u]) {
    if (room == NULL) {
        return false;
    }
    char generated_token[TOKEN_HEX_LENGTH + 1u];
    char generated_code[ROOM_CODE_LENGTH + 1u];
    bool unique = false;
    for (int attempt = 0; attempt < 8 && !unique; ++attempt) {
        if (!generate_token(generated_token) || !generate_room_code(generated_code)) {
            return false;
        }
        unique = token_is_unique_locked(generated_token) &&
                 room_code_is_unique_locked(generated_code);
    }
    if (!unique) {
        return false;
    }
    room_clear(room);
    room->phase = ROOM_WAITING;
    room->is_public = is_public;
    memcpy(room->room_code, generated_code, sizeof(room->room_code));
    memcpy(room->player_token[0], generated_token, sizeof(room->player_token[0]));
    room->sequence = 1u;
    room->created_at = time(NULL);
    room->last_activity = room->created_at;
    room->result = 0;
    room->last_from = -1;
    room->last_to = -1;
    chess_position_init(&room->position);
    room->history[0] = room->position;
    room->ply = 0u;
    memcpy(token, generated_token, sizeof(generated_token));
    return true;
}

static bool issue_new_token_locked(GameRoom *room, int seat,
                                   char token[TOKEN_HEX_LENGTH + 1u]) {
    if (room == NULL || seat < 0 || seat > 1 || token == NULL) {
        return false;
    }
    char generated[TOKEN_HEX_LENGTH + 1u];
    bool unique = false;
    for (int attempt = 0; attempt < 8 && !unique; ++attempt) {
        if (!generate_token(generated)) {
            return false;
        }
        unique = token_is_unique_locked(generated);
    }
    if (!unique) {
        return false;
    }
    memcpy(room->player_token[seat], generated, sizeof(generated));
    memcpy(token, generated, sizeof(generated));
    return true;
}

static int local_side_for_seat(int seat) {
    return seat == 0 ? CHESS_WHITE : CHESS_BLACK;
}

static void make_session_response(const GameRoom *room, int seat,
                                  const char *token, char *output,
                                  size_t output_size) {
    (void)snprintf(output, output_size, "SESSION|%s|%s|%d|%s|%llu",
                   token, room->room_code, local_side_for_seat(seat),
                   phase_name(room->phase),
                   (unsigned long long)room->sequence);
}

static char piece_to_char(int piece) {
    static const char names[7] = {'.', 'P', 'N', 'B', 'R', 'Q', 'K'};
    const int type = piece < 0 ? -piece : piece;
    if (type < CHESS_EMPTY || type > CHESS_KING) {
        return '?';
    }
    char output = names[type];
    if (piece < 0) {
        output = (char)(output - 'A' + 'a');
    }
    return output;
}

static void make_state_response(const GameRoom *room, int seat,
                                char *output, size_t output_size) {
    char board[CHESS_BOARD_SQUARES + 1];
    for (int square = 0; square < CHESS_BOARD_SQUARES; ++square) {
        board[square] = piece_to_char(room->position.board[square]);
    }
    board[CHESS_BOARD_SQUARES] = '\0';
    (void)snprintf(output, output_size,
                   "STATE|%llu|%s|%d|%u|%d|%u|%u|%s|%s|%d|%d|%d|%d",
                   (unsigned long long)room->sequence,
                   phase_name(room->phase),
                   room->position.side_to_move,
                   (unsigned)room->position.castling_rights,
                   (int)room->position.en_passant_square,
                   (unsigned)room->position.halfmove_clock,
                   (unsigned)room->position.fullmove_number,
                   board,
                   room->room_code,
                   local_side_for_seat(seat),
                   room->result,
                   room->last_from,
                   room->last_to);
}

static void append_history(GameRoom *room) {
    if (room->ply == SERVER_MAX_PLY) {
        memmove(room->history, room->history + 1u,
                SERVER_MAX_PLY * sizeof(room->history[0]));
        room->ply = SERVER_MAX_PLY - 1u;
    }
    room->history[room->ply + 1u] = room->position;
    ++room->ply;
}

static bool room_has_threefold_repetition(const GameRoom *room) {
    size_t repeated = 0u;
    for (size_t i = 0u; i <= room->ply; ++i) {
        if (chess_same_repetition_position(&room->position, &room->history[i])) {
            ++repeated;
            if (repeated >= 3u) {
                return true;
            }
        }
    }
    return false;
}

static void update_room_after_move(GameRoom *room) {
    append_history(room);
    if (room->sequence < UINT64_MAX) {
        ++room->sequence;
    }
    room->last_activity = time(NULL);
    const ChessStatus status = chess_position_status(&room->position);
    if (status == CHESS_STATUS_CHECKMATE) {
        room->result = -room->position.side_to_move;
        room->phase = ROOM_FINISHED;
    } else if (status == CHESS_STATUS_STALEMATE ||
               status == CHESS_STATUS_DRAW_FIFTY_MOVE ||
               status == CHESS_STATUS_DRAW_MATERIAL ||
               room_has_threefold_repetition(room)) {
        room->result = 2;
        room->phase = ROOM_FINISHED;
    }
}

static bool split_target(const char *target, char *path, size_t path_capacity) {
    if (target == NULL || path == NULL || path_capacity == 0u) {
        return false;
    }
    const char *query = strchr(target, '?');
    const size_t path_length = query != NULL
        ? (size_t)(query - target) : strlen(target);
    if (path_length == 0u || path_length >= path_capacity) {
        return false;
    }
    memcpy(path, target, path_length);
    path[path_length] = '\0';
    return true;
}

static bool acquire_join_rate_limit(time_t now) {
    if (g_join_window_start == 0 || difftime(now, g_join_window_start) >= 60.0) {
        g_join_window_start = now;
        g_join_attempts = 0u;
    }
    if (g_join_attempts >= 40u) {
        return false;
    }
    ++g_join_attempts;
    return true;
}

static bool acquire_creation_rate_limit(time_t now) {
    if (g_session_creation_window_start == 0 ||
        difftime(now, g_session_creation_window_start) >= 60.0) {
        g_session_creation_window_start = now;
        g_session_creation_attempts = 0u;
    }
    if (g_session_creation_attempts >= 120u) {
        return false;
    }
    ++g_session_creation_attempts;
    return true;
}

static void handle_create(int socket_fd, bool is_public) {
    char body[160];
    char token[TOKEN_HEX_LENGTH + 1u];
    pthread_mutex_lock(&g_rooms_mutex);
    const time_t now = time(NULL);
    prune_rooms_locked(now);
    if (!acquire_creation_rate_limit(now)) {
        pthread_mutex_unlock(&g_rooms_mutex);
        send_response(socket_fd, 429, "Too Many Requests", "ERR|TRY_LATER");
        return;
    }
    GameRoom *room = find_free_room_locked();
    if (room == NULL) {
        pthread_mutex_unlock(&g_rooms_mutex);
        send_response(socket_fd, 503, "Service Unavailable", "ERR|SERVER_BUSY");
        return;
    }
    if (!initialize_room_locked(room, is_public, token)) {
        pthread_mutex_unlock(&g_rooms_mutex);
        send_response(socket_fd, 500, "Internal Server Error", "ERR|RANDOM_SOURCE");
        return;
    }
    make_session_response(room, 0, token, body, sizeof(body));
    pthread_mutex_unlock(&g_rooms_mutex);
    send_response(socket_fd, 200, "OK", body);
}

static void handle_join(int socket_fd, const char *request_body) {
    char code[ROOM_CODE_LENGTH + 1u];
    char token[TOKEN_HEX_LENGTH + 1u];
    char body[160];
    if (!get_form_field(request_body, "code", code, sizeof(code)) ||
        !valid_room_code(code)) {
        send_response(socket_fd, 400, "Bad Request", "ERR|INVALID_CODE");
        return;
    }

    pthread_mutex_lock(&g_rooms_mutex);
    prune_rooms_locked(time(NULL));
    if (!acquire_join_rate_limit(time(NULL))) {
        pthread_mutex_unlock(&g_rooms_mutex);
        send_response(socket_fd, 429, "Too Many Requests", "ERR|TRY_LATER");
        return;
    }
    GameRoom *room = find_room_by_code_locked(code);
    if (room == NULL || room->phase != ROOM_WAITING) {
        pthread_mutex_unlock(&g_rooms_mutex);
        send_response(socket_fd, 404, "Not Found", "ERR|ROOM_NOT_AVAILABLE");
        return;
    }
    if (!issue_new_token_locked(room, 1, token)) {
        pthread_mutex_unlock(&g_rooms_mutex);
        send_response(socket_fd, 500, "Internal Server Error", "ERR|RANDOM_SOURCE");
        return;
    }
    room->phase = ROOM_ACTIVE;
    room->sequence++;
    room->last_activity = time(NULL);
    make_session_response(room, 1, token, body, sizeof(body));
    pthread_mutex_unlock(&g_rooms_mutex);
    send_response(socket_fd, 200, "OK", body);
}

static void handle_matchmake(int socket_fd) {
    char token[TOKEN_HEX_LENGTH + 1u];
    char body[160];
    pthread_mutex_lock(&g_rooms_mutex);
    const time_t now = time(NULL);
    prune_rooms_locked(now);
    if (!acquire_creation_rate_limit(now)) {
        pthread_mutex_unlock(&g_rooms_mutex);
        send_response(socket_fd, 429, "Too Many Requests", "ERR|TRY_LATER");
        return;
    }
    GameRoom *waiting_room = NULL;
    for (size_t i = 0u; i < SERVER_MAX_ROOMS; ++i) {
        if (g_rooms[i].phase == ROOM_WAITING && g_rooms[i].is_public) {
            if (waiting_room == NULL ||
                g_rooms[i].created_at < waiting_room->created_at) {
                waiting_room = &g_rooms[i];
            }
        }
    }
    if (waiting_room != NULL) {
        if (!issue_new_token_locked(waiting_room, 1, token)) {
            pthread_mutex_unlock(&g_rooms_mutex);
            send_response(socket_fd, 500, "Internal Server Error", "ERR|RANDOM_SOURCE");
            return;
        }
        waiting_room->phase = ROOM_ACTIVE;
        waiting_room->sequence++;
        waiting_room->last_activity = now;
        make_session_response(waiting_room, 1, token, body, sizeof(body));
        pthread_mutex_unlock(&g_rooms_mutex);
        send_response(socket_fd, 200, "OK", body);
        return;
    }

    GameRoom *room = find_free_room_locked();
    if (room == NULL) {
        pthread_mutex_unlock(&g_rooms_mutex);
        send_response(socket_fd, 503, "Service Unavailable", "ERR|SERVER_BUSY");
        return;
    }
    if (!initialize_room_locked(room, true, token)) {
        pthread_mutex_unlock(&g_rooms_mutex);
        send_response(socket_fd, 500, "Internal Server Error", "ERR|RANDOM_SOURCE");
        return;
    }
    make_session_response(room, 0, token, body, sizeof(body));
    pthread_mutex_unlock(&g_rooms_mutex);
    send_response(socket_fd, 200, "OK", body);
}

static void handle_state(int socket_fd, const char *request_body) {
    char token[TOKEN_HEX_LENGTH + 1u];
    char body[512];
    if (!get_form_field(request_body, "token", token, sizeof(token)) ||
        !valid_token(token)) {
        send_response(socket_fd, 400, "Bad Request", "ERR|INVALID_TOKEN");
        return;
    }
    pthread_mutex_lock(&g_rooms_mutex);
    prune_rooms_locked(time(NULL));
    int seat = -1;
    GameRoom *room = find_room_by_token_locked(token, &seat);
    if (room == NULL) {
        pthread_mutex_unlock(&g_rooms_mutex);
        send_response(socket_fd, 401, "Unauthorized", "ERR|SESSION_EXPIRED");
        return;
    }
    room->last_activity = time(NULL);
    make_state_response(room, seat, body, sizeof(body));
    pthread_mutex_unlock(&g_rooms_mutex);
    send_response(socket_fd, 200, "OK", body);
}

static void handle_move(int socket_fd, const char *request_body) {
    char token[TOKEN_HEX_LENGTH + 1u];
    char from_text[16];
    char to_text[16];
    char promotion_text[16];
    char sequence_text[32];
    int from = 0;
    int to = 0;
    int promotion = 0;
    uint64_t expected_sequence = 0u;
    if (!get_form_field(request_body, "token", token, sizeof(token)) ||
        !valid_token(token) ||
        !get_form_field(request_body, "from", from_text, sizeof(from_text)) ||
        !get_form_field(request_body, "to", to_text, sizeof(to_text)) ||
        !get_form_field(request_body, "promotion", promotion_text,
                        sizeof(promotion_text)) ||
        !get_form_field(request_body, "seq", sequence_text,
                        sizeof(sequence_text)) ||
        !parse_signed_integer(from_text, 0, 63, &from) ||
        !parse_signed_integer(to_text, 0, 63, &to) ||
        !parse_signed_integer(promotion_text, 0, CHESS_KING, &promotion) ||
        (promotion != 0 && promotion != CHESS_QUEEN && promotion != CHESS_ROOK &&
         promotion != CHESS_BISHOP && promotion != CHESS_KNIGHT) ||
        !parse_unsigned_64(sequence_text, &expected_sequence)) {
        send_response(socket_fd, 400, "Bad Request", "ERR|INVALID_MOVE");
        return;
    }

    pthread_mutex_lock(&g_rooms_mutex);
    prune_rooms_locked(time(NULL));
    int seat = -1;
    GameRoom *room = find_room_by_token_locked(token, &seat);
    if (room == NULL) {
        pthread_mutex_unlock(&g_rooms_mutex);
        send_response(socket_fd, 401, "Unauthorized", "ERR|SESSION_EXPIRED");
        return;
    }
    if (room->phase != ROOM_ACTIVE) {
        pthread_mutex_unlock(&g_rooms_mutex);
        send_response(socket_fd, 409, "Conflict", "ERR|GAME_NOT_ACTIVE");
        return;
    }
    if (expected_sequence != room->sequence) {
        pthread_mutex_unlock(&g_rooms_mutex);
        send_response(socket_fd, 409, "Conflict", "ERR|STALE_STATE");
        return;
    }
    const int player_side = local_side_for_seat(seat);
    if (room->position.side_to_move != player_side) {
        pthread_mutex_unlock(&g_rooms_mutex);
        send_response(socket_fd, 403, "Forbidden", "ERR|NOT_YOUR_TURN");
        return;
    }

    ChessMove move;
    memset(&move, 0, sizeof(move));
    move.from = (uint8_t)from;
    move.to = (uint8_t)to;
    move.promotion = (int8_t)promotion;
    if (!chess_apply_move(&room->position, move)) {
        pthread_mutex_unlock(&g_rooms_mutex);
        send_response(socket_fd, 422, "Unprocessable Content", "ERR|ILLEGAL_MOVE");
        return;
    }
    room->last_from = from;
    room->last_to = to;
    update_room_after_move(room);
    char response[64];
    (void)snprintf(response, sizeof(response), "OK|%llu",
                   (unsigned long long)room->sequence);
    pthread_mutex_unlock(&g_rooms_mutex);
    send_response(socket_fd, 200, "OK", response);
}

static void handle_leave(int socket_fd, const char *request_body) {
    char token[TOKEN_HEX_LENGTH + 1u];
    if (!get_form_field(request_body, "token", token, sizeof(token)) ||
        !valid_token(token)) {
        send_response(socket_fd, 400, "Bad Request", "ERR|INVALID_TOKEN");
        return;
    }
    pthread_mutex_lock(&g_rooms_mutex);
    int seat = -1;
    GameRoom *room = find_room_by_token_locked(token, &seat);
    if (room != NULL && (room->phase == ROOM_WAITING || room->phase == ROOM_ACTIVE)) {
        room->phase = ROOM_ABANDONED;
        room->result = room->player_token[seat == 0 ? 1 : 0][0] == '\0'
            ? 2 : local_side_for_seat(seat == 0 ? 1 : 0);
        room->last_activity = time(NULL);
        if (room->sequence < UINT64_MAX) {
            ++room->sequence;
        }
    }
    pthread_mutex_unlock(&g_rooms_mutex);
    send_response(socket_fd, 200, "OK", "OK");
}

static void route_request(int socket_fd, const HttpRequest *request) {
    char path[128];
    if (!split_target(request->target, path, sizeof(path))) {
        send_response(socket_fd, 400, "Bad Request", "ERR|BAD_PATH");
        return;
    }
    if (strcmp(request->method, "GET") == 0 && strcmp(path, "/health") == 0) {
        send_response(socket_fd, 200, "OK", "OK");
    } else if (strcmp(request->method, "POST") == 0 &&
               strcmp(path, "/api/create") == 0) {
        handle_create(socket_fd, false);
    } else if (strcmp(request->method, "POST") == 0 &&
               strcmp(path, "/api/join") == 0) {
        handle_join(socket_fd, request->body);
    } else if (strcmp(request->method, "POST") == 0 &&
               strcmp(path, "/api/match") == 0) {
        handle_matchmake(socket_fd);
    } else if (strcmp(request->method, "POST") == 0 &&
               strcmp(path, "/api/state") == 0) {
        handle_state(socket_fd, request->body);
    } else if (strcmp(request->method, "POST") == 0 &&
               strcmp(path, "/api/move") == 0) {
        handle_move(socket_fd, request->body);
    } else if (strcmp(request->method, "POST") == 0 &&
               strcmp(path, "/api/leave") == 0) {
        handle_leave(socket_fd, request->body);
    } else {
        send_response(socket_fd, 404, "Not Found", "ERR|NOT_FOUND");
    }
}

static void set_socket_timeouts(int socket_fd) {
    const struct timeval timeout = {5, 0};
    (void)setsockopt(socket_fd, SOL_SOCKET, SO_RCVTIMEO,
                     &timeout, sizeof(timeout));
    (void)setsockopt(socket_fd, SOL_SOCKET, SO_SNDTIMEO,
                     &timeout, sizeof(timeout));
}

static void *serve_client(void *argument) {
    const int socket_fd = (int)(intptr_t)argument;
    set_socket_timeouts(socket_fd);
    HttpRequest request;
    if (read_http_request(socket_fd, &request)) {
        route_request(socket_fd, &request);
    } else {
        send_response(socket_fd, 400, "Bad Request", "ERR|BAD_REQUEST");
    }
    (void)shutdown(socket_fd, SHUT_RDWR);
    (void)close(socket_fd);
    (void)sem_post(&g_worker_slots);
    return NULL;
}

static int parse_port(const char *text, int fallback) {
    if (text == NULL || *text == '\0') {
        return fallback;
    }
    int port = 0;
    return parse_signed_integer(text, 1, 65535, &port) ? port : fallback;
}

int main(void) {
    const char *bind_address = getenv("CHESS_BIND");
    if (bind_address == NULL || *bind_address == '\0') {
        bind_address = "127.0.0.1";
    }
    const int port = parse_port(getenv("CHESS_PORT"), 8080);
    struct in_addr address;
    if (inet_pton(AF_INET, bind_address, &address) != 1) {
        (void)fprintf(stderr, "Invalid CHESS_BIND IPv4 address\n");
        return EXIT_FAILURE;
    }

    (void)signal(SIGPIPE, SIG_IGN);
    if (sem_init(&g_worker_slots, 0, MAX_WORKERS) != 0) {
        perror("sem_init");
        return EXIT_FAILURE;
    }
    const int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) {
        perror("socket");
        (void)sem_destroy(&g_worker_slots);
        return EXIT_FAILURE;
    }
    const int reuse = 1;
    (void)setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in server_address;
    memset(&server_address, 0, sizeof(server_address));
    server_address.sin_family = AF_INET;
    server_address.sin_addr = address;
    server_address.sin_port = htons((uint16_t)port);
    if (bind(server_fd, (const struct sockaddr *)&server_address,
             sizeof(server_address)) != 0) {
        perror("bind");
        (void)close(server_fd);
        (void)sem_destroy(&g_worker_slots);
        return EXIT_FAILURE;
    }
    if (listen(server_fd, MAX_WORKERS) != 0) {
        perror("listen");
        (void)close(server_fd);
        (void)sem_destroy(&g_worker_slots);
        return EXIT_FAILURE;
    }

    (void)fprintf(stderr,
                  "Knight Forge C server listening on %s:%d (put HTTPS/TLS in front)\n",
                  bind_address, port);
    for (;;) {
        struct sockaddr_in client_address;
        socklen_t client_length = (socklen_t)sizeof(client_address);
        const int client_fd = accept(server_fd,
                                     (struct sockaddr *)&client_address,
                                     &client_length);
        if (client_fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("accept");
            continue;
        }
        if (sem_trywait(&g_worker_slots) != 0) {
            send_response(client_fd, 503, "Service Unavailable", "ERR|BUSY");
            (void)close(client_fd);
            continue;
        }
        pthread_t worker;
        if (pthread_create(&worker, NULL, serve_client,
                           (void *)(intptr_t)client_fd) != 0) {
            (void)sem_post(&g_worker_slots);
            send_response(client_fd, 503, "Service Unavailable", "ERR|BUSY");
            (void)close(client_fd);
            continue;
        }
        (void)pthread_detach(worker);
    }
}
