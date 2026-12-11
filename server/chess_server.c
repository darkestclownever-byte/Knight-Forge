#define _POSIX_C_SOURCE 200809L

#include "../app/src/main/cpp/chess_engine.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <limits.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <pthread.h>
#include <sqlite3.h>
#include <semaphore.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define SERVER_MAX_ROOMS 128
#define SERVER_MAX_PLY 512u
#define ROOM_CODE_LENGTH 8u
#define TOKEN_HEX_LENGTH 64u
#define REQUEST_HEADER_LIMIT 8192u
#define REQUEST_BODY_LIMIT 16384u
#define REQUEST_BUFFER_SIZE (REQUEST_HEADER_LIMIT + REQUEST_BODY_LIMIT + 1u)
#define VOICE_SIGNAL_CAPACITY 32u
#define VOICE_SIGNAL_PAYLOAD_CAPACITY 4096u
#define VOICE_CALL_ID_LENGTH 32u
#define ACCOUNT_USERNAME_MIN_LENGTH 3u
#define ACCOUNT_USERNAME_MAX_LENGTH 24u
#define FIREBASE_ID_TOKEN_CAPACITY 8192u
#define FIREBASE_UID_CAPACITY 129u
#define FIREBASE_LOOKUP_RESPONSE_CAPACITY 8192u
#define ACCOUNT_PASSWORD_MIN_LENGTH 10u
#define ACCOUNT_PASSWORD_MAX_LENGTH 128u
#define ACCOUNT_PBKDF2_ITERATIONS 310000
#define ACCOUNT_SESSION_SECONDS (30LL * 24LL * 60LL * 60LL)
#define PUZZLE_CATALOG_COUNT 3000
#define PUZZLES_PER_DAY 3
#define PUZZLE_ID_CAPACITY 64u
#define PUZZLE_FEN_CAPACITY 160u
#define PUZZLE_MOVES_CAPACITY 1024u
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
    uint64_t id;
    int sender_seat;
    char call_id[VOICE_CALL_ID_LENGTH + 1u];
    char kind[16];
    char payload[VOICE_SIGNAL_PAYLOAD_CAPACITY];
} VoiceSignal;

typedef struct {
    RoomPhase phase;
    bool is_public;
    char room_code[ROOM_CODE_LENGTH + 1u];
    char player_token[2][TOKEN_HEX_LENGTH + 1u];
    ChessPosition position;
    ChessPosition history[SERVER_MAX_PLY + 1u];
    size_t ply;
    VoiceSignal voice_signals[VOICE_SIGNAL_CAPACITY];
    size_t voice_signal_head;
    size_t voice_signal_count;
    uint64_t voice_signal_next_id;
    unsigned voice_signal_attempts[2];
    time_t voice_signal_window_start[2];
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

typedef struct {
    char body[FIREBASE_LOOKUP_RESPONSE_CAPACITY];
    size_t length;
} FirebaseLookupResponse;

static GameRoom g_rooms[SERVER_MAX_ROOMS];
static pthread_mutex_t g_rooms_mutex = PTHREAD_MUTEX_INITIALIZER;
static sqlite3 *g_database;
static pthread_mutex_t g_database_mutex = PTHREAD_MUTEX_INITIALIZER;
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

static bool valid_voice_call_id(const char *call_id) {
    if (call_id == NULL || strlen(call_id) != VOICE_CALL_ID_LENGTH) {
        return false;
    }
    for (size_t i = 0u; i < VOICE_CALL_ID_LENGTH; ++i) {
        if (!isxdigit((unsigned char)call_id[i])) {
            return false;
        }
    }
    return true;
}

static bool valid_voice_kind(const char *kind) {
    return kind != NULL &&
        (strcmp(kind, "offer") == 0 || strcmp(kind, "answer") == 0 ||
         strcmp(kind, "candidate") == 0 || strcmp(kind, "mic") == 0 ||
         strcmp(kind, "bye") == 0);
}

static bool valid_base64_payload(const char *payload) {
    if (payload == NULL) {
        return false;
    }
    const size_t length = strlen(payload);
    if (length >= VOICE_SIGNAL_PAYLOAD_CAPACITY || length % 4u != 0u) {
        return false;
    }
    size_t padding = 0u;
    for (size_t i = 0u; i < length; ++i) {
        const unsigned char value = (unsigned char)payload[i];
        if (value == '=') {
            ++padding;
            if (i < length - 2u || padding > 2u) {
                return false;
            }
        } else if (padding > 0u ||
                   !((value >= 'A' && value <= 'Z') ||
                     (value >= 'a' && value <= 'z') ||
                     (value >= '0' && value <= '9') || value == '+' ||
                     value == '/')) {
            return false;
        }
    }
    return true;
}

static bool valid_turn_uri_list(const char *uri_list) {
    if (uri_list == NULL || *uri_list == '\0' ||
        strlen(uri_list) >= 512u || strchr(uri_list, '|') != NULL) {
        return false;
    }
    const char *cursor = uri_list;
    while (*cursor != '\0') {
        const char *end = strchr(cursor, ',');
        if (end == NULL) {
            end = cursor + strlen(cursor);
        }
        const size_t length = (size_t)(end - cursor);
        const size_t scheme_length = strncmp(cursor, "turn:", 5u) == 0
            ? 5u : (strncmp(cursor, "turns:", 6u) == 0 ? 6u : 0u);
        if (scheme_length == 0u || length <= scheme_length) {
            return false;
        }
        for (const char *item = cursor; item < end; ++item) {
            if (isspace((unsigned char)*item) ||
                (unsigned char)*item < 0x21u || *item == '|') {
                return false;
            }
        }
        if (*end == ',' && end[1] == '\0') {
            return false;
        }
        cursor = *end == ',' ? end + 1 : end;
    }
    return true;
}

static bool valid_stun_uri(const char *uri) {
    if (uri == NULL || *uri == '\0' || strlen(uri) >= 256u ||
        strchr(uri, '|') != NULL) {
        return false;
    }
    const size_t scheme_length = strncmp(uri, "stun:", 5u) == 0
        ? 5u : (strncmp(uri, "stuns:", 6u) == 0 ? 6u : 0u);
    if (scheme_length == 0u || uri[scheme_length] == '\0') {
        return false;
    }
    for (const char *item = uri; *item != '\0'; ++item) {
        if (isspace((unsigned char)*item) || (unsigned char)*item < 0x21u) {
            return false;
        }
    }
    return true;
}

static bool create_turn_credentials(const GameRoom *room, int seat,
                                    char *stun_uri, size_t stun_uri_capacity,
                                    char *turn_uris, size_t turn_uris_capacity,
                                    char *username, size_t username_capacity,
                                    char *credential, size_t credential_capacity) {
    if (room == NULL || seat < 0 || seat > 1 || stun_uri == NULL ||
        stun_uri_capacity == 0u || turn_uris == NULL ||
        turn_uris_capacity == 0u || username == NULL ||
        username_capacity == 0u || credential == NULL ||
        credential_capacity == 0u) {
        return false;
    }
    const char *configured_stun = getenv("CHESS_STUN_URI");
    const char *configured_turn = getenv("CHESS_TURN_URIS");
    const char *secret = getenv("CHESS_TURN_SECRET");
    if (configured_stun == NULL || !valid_stun_uri(configured_stun) ||
        configured_turn == NULL || !valid_turn_uri_list(configured_turn) ||
        secret == NULL || strlen(secret) < 32u) {
        return false;
    }
    const size_t secret_length = strlen(secret);
    if (secret_length > (size_t)INT_MAX) {
        return false;
    }
    const long long expiry = (long long)time(NULL) + 24LL * 60LL * 60LL;
    const int username_length = snprintf(username, username_capacity,
        "%lld:%s-%d", expiry, room->room_code, seat);
    if (username_length <= 0 || (size_t)username_length >= username_capacity) {
        return false;
    }
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digest_length = 0u;
    if (HMAC(EVP_sha1(), secret, (int)secret_length,
             (const unsigned char *)username, (size_t)username_length,
             digest, &digest_length) == NULL) {
        return false;
    }
    const int credential_length = EVP_EncodeBlock(
        (unsigned char *)credential, digest, (int)digest_length);
    if (credential_length <= 0 ||
        (size_t)credential_length >= credential_capacity) {
        return false;
    }
    credential[credential_length] = '\0';
    (void)snprintf(stun_uri, stun_uri_capacity, "%s", configured_stun);
    (void)snprintf(turn_uris, turn_uris_capacity, "%s", configured_turn);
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

static bool constant_time_equal(const unsigned char *left,
                                const unsigned char *right, size_t length) {
    if (left == NULL || right == NULL) {
        return false;
    }
    unsigned char difference = 0u;
    for (size_t i = 0u; i < length; ++i) {
        difference |= (unsigned char)(left[i] ^ right[i]);
    }
    return difference == 0u;
}

static bool sha256_bytes(const void *data, size_t length,
                         unsigned char digest[32]) {
    unsigned int digest_length = 0u;
    return data != NULL && digest != NULL &&
        EVP_Digest(data, length, digest, &digest_length, EVP_sha256(), NULL) == 1 &&
        digest_length == 32u;
}

static bool hash_account_password(const char *password,
                                  const unsigned char salt[16],
                                  unsigned char hash[32]) {
    if (password == NULL || salt == NULL || hash == NULL ||
        strlen(password) > ACCOUNT_PASSWORD_MAX_LENGTH) {
        return false;
    }
    return PKCS5_PBKDF2_HMAC(password, (int)strlen(password), salt, 16,
                             ACCOUNT_PBKDF2_ITERATIONS, EVP_sha256(), 32,
                             hash) == 1;
}

static bool valid_username(const char *username) {
    if (username == NULL) {
        return false;
    }
    const size_t length = strlen(username);
    if (length < ACCOUNT_USERNAME_MIN_LENGTH ||
        length > ACCOUNT_USERNAME_MAX_LENGTH) {
        return false;
    }
    for (size_t i = 0u; i < length; ++i) {
        const unsigned char value = (unsigned char)username[i];
        if (!((value >= 'a' && value <= 'z') ||
              (value >= 'A' && value <= 'Z') ||
              (value >= '0' && value <= '9') || value == '_')) {
            return false;
        }
    }
    return true;
}

static bool is_firebase_generated_username(const char *username) {
    if (username == NULL || strlen(username) != ACCOUNT_USERNAME_MAX_LENGTH ||
        tolower((unsigned char)username[0]) != 'g' || username[1] != '_') {
        return false;
    }
    for (size_t index = 2u; index < ACCOUNT_USERNAME_MAX_LENGTH; ++index) {
        if (!isxdigit((unsigned char)username[index])) {
            return false;
        }
    }
    return true;
}

static bool valid_password(const char *password) {
    if (password == NULL) {
        return false;
    }
    const size_t length = strlen(password);
    if (length < ACCOUNT_PASSWORD_MIN_LENGTH ||
        length > ACCOUNT_PASSWORD_MAX_LENGTH) {
        return false;
    }
    for (size_t i = 0u; i < length; ++i) {
        if ((unsigned char)password[i] < 0x20u || password[i] == '\0') {
            return false;
        }
    }
    return true;
}

static bool create_account_session_locked(sqlite3_int64 account_id,
                                          char token[TOKEN_HEX_LENGTH + 1u]) {
    unsigned char token_hash[32];
    sqlite3_stmt *statement = NULL;
    if (!generate_token(token) || !sha256_bytes(token, strlen(token), token_hash) ||
        sqlite3_prepare_v2(g_database,
            "INSERT INTO sessions(token_hash, account_id, created_at, expires_at) "
            "VALUES(?1, ?2, ?3, ?4)", -1, &statement, NULL) != SQLITE_OK) {
        return false;
    }
    const sqlite3_int64 now = (sqlite3_int64)time(NULL);
    const int bind_ok =
        sqlite3_bind_blob(statement, 1, token_hash, (int)sizeof(token_hash),
                          SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_bind_int64(statement, 2, account_id) == SQLITE_OK &&
        sqlite3_bind_int64(statement, 3, now) == SQLITE_OK &&
        sqlite3_bind_int64(statement, 4, now + ACCOUNT_SESSION_SECONDS) == SQLITE_OK;
    const bool success = bind_ok && sqlite3_step(statement) == SQLITE_DONE;
    sqlite3_finalize(statement);
    if (!success) {
        token[0] = '\0';
    }
    return success;
}

static bool resolve_account_id(const char *token, sqlite3_int64 *account_id) {
    if (!valid_token(token) || account_id == NULL) {
        return false;
    }
    unsigned char token_hash[32];
    if (!sha256_bytes(token, strlen(token), token_hash)) {
        return false;
    }
    pthread_mutex_lock(&g_database_mutex);
    sqlite3_stmt *statement = NULL;
    bool success = false;
    if (sqlite3_prepare_v2(g_database,
            "SELECT account_id FROM sessions WHERE token_hash = ?1 AND expires_at > ?2",
            -1, &statement, NULL) == SQLITE_OK &&
        sqlite3_bind_blob(statement, 1, token_hash, (int)sizeof(token_hash),
                          SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_bind_int64(statement, 2, (sqlite3_int64)time(NULL)) == SQLITE_OK &&
        sqlite3_step(statement) == SQLITE_ROW) {
        *account_id = sqlite3_column_int64(statement, 0);
        success = *account_id > 0;
    }
    sqlite3_finalize(statement);
    pthread_mutex_unlock(&g_database_mutex);
    return success;
}

static bool parse_uci_move_text(const char *text, ChessMove *move) {
    if (text == NULL || move == NULL) {
        return false;
    }
    const size_t length = strlen(text);
    if (length != 4u && length != 5u) {
        return false;
    }
    if (text[0] < 'a' || text[0] > 'h' || text[1] < '1' || text[1] > '8' ||
        text[2] < 'a' || text[2] > 'h' || text[3] < '1' || text[3] > '8') {
        return false;
    }
    int promotion = 0;
    if (length == 5u) {
        switch (text[4]) {
            case 'q': promotion = CHESS_QUEEN; break;
            case 'r': promotion = CHESS_ROOK; break;
            case 'b': promotion = CHESS_BISHOP; break;
            case 'n': promotion = CHESS_KNIGHT; break;
            default: return false;
        }
    }
    memset(move, 0, sizeof(*move));
    move->from = (uint8_t)((text[1] - '1') * 8 + text[0] - 'a');
    move->to = (uint8_t)((text[3] - '1') * 8 + text[2] - 'a');
    move->promotion = (int8_t)promotion;
    return true;
}

static bool apply_uci_move(ChessPosition *position, const char *text) {
    ChessMove move;
    return position != NULL && parse_uci_move_text(text, &move) &&
           chess_apply_move(position, move);
}

static bool split_puzzle_moves(const char *text, char moves[][6],
                               size_t capacity, size_t *count) {
    if (text == NULL || moves == NULL || capacity == 0u || count == NULL) {
        return false;
    }
    *count = 0u;
    const char *cursor = text;
    while (*cursor != '\0') {
        while (*cursor == ' ' || *cursor == '\t' || *cursor == '\r' ||
               *cursor == '\n') {
            ++cursor;
        }
        if (*cursor == '\0') {
            break;
        }
        const char *end = cursor;
        while (*end != '\0' && *end != ' ' && *end != '\t' &&
               *end != '\r' && *end != '\n') {
            ++end;
        }
        const size_t length = (size_t)(end - cursor);
        if ((length != 4u && length != 5u) || *count >= capacity) {
            return false;
        }
        char candidate[6];
        memcpy(candidate, cursor, length);
        candidate[length] = '\0';
        ChessMove parsed;
        if (!parse_uci_move_text(candidate, &parsed)) {
            return false;
        }
        memcpy(moves[*count], candidate, length + 1u);
        ++*count;
        cursor = end;
    }
    return *count >= 1u;
}

static bool valid_puzzle_record(const char *fen, const char *move_text) {
    ChessPosition position;
    char moves[256][6];
    size_t count = 0u;
    if (!chess_position_from_fen(fen, &position) ||
        !split_puzzle_moves(move_text, moves,
                            sizeof(moves) / sizeof(moves[0]), &count)) {
        return false;
    }
    for (size_t i = 0u; i < count; ++i) {
        if (!apply_uci_move(&position, moves[i])) {
            return false;
        }
    }
    return true;
}

static bool format_utc_day(time_t now, char day[11], time_t *reset_at) {
    struct tm utc;
    if (day == NULL || gmtime_r(&now, &utc) == NULL ||
        strftime(day, 11u, "%Y-%m-%d", &utc) != 10u) {
        return false;
    }
    if (reset_at != NULL) {
        const time_t seconds_today = (time_t)utc.tm_hour * 3600 +
            (time_t)utc.tm_min * 60 + (time_t)utc.tm_sec;
        *reset_at = now - seconds_today + 24 * 60 * 60;
    }
    return true;
}

static bool database_count_puzzles(int *count) {
    sqlite3_stmt *statement = NULL;
    if (count == NULL || sqlite3_prepare_v2(g_database,
            "SELECT COUNT(*) FROM puzzles", -1, &statement, NULL) != SQLITE_OK) {
        return false;
    }
    const bool success = sqlite3_step(statement) == SQLITE_ROW;
    if (success) {
        *count = sqlite3_column_int(statement, 0);
    }
    sqlite3_finalize(statement);
    return success;
}

static bool import_puzzle_catalog(const char *path) {
    int existing = 0;
    if (!database_count_puzzles(&existing)) {
        return false;
    }
    if (existing == PUZZLE_CATALOG_COUNT) {
        return true;
    }
    if (existing != 0) {
        (void)fprintf(stderr, "Puzzle database has %d rows; expected 0 or %d\n",
                      existing, PUZZLE_CATALOG_COUNT);
        return false;
    }
    FILE *file = fopen(path, "r");
    if (file == NULL) {
        perror("open puzzle catalog");
        return false;
    }
    if (sqlite3_exec(g_database, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) {
        (void)fclose(file);
        return false;
    }
    sqlite3_stmt *insert = NULL;
    bool success = sqlite3_prepare_v2(g_database,
        "INSERT INTO puzzles(puzzle_id, rating, fen, moves) VALUES(?1, ?2, ?3, ?4)",
        -1, &insert, NULL) == SQLITE_OK;
    char line[4096];
    int imported = 0;
    while (success && fgets(line, sizeof(line), file) != NULL) {
        const size_t line_length = strlen(line);
        if (line_length == 0u || line[0] == '#') {
            continue;
        }
        if (line_length == sizeof(line) - 1u && line[line_length - 1u] != '\n') {
            success = false;
            break;
        }
        line[strcspn(line, "\r\n")] = '\0';
        char *first = strchr(line, '|');
        if (first == NULL) { success = false; break; }
        *first++ = '\0';
        char *second = strchr(first, '|');
        if (second == NULL) { success = false; break; }
        *second++ = '\0';
        char *third = strchr(second, '|');
        if (third == NULL) { success = false; break; }
        *third++ = '\0';
        int rating = 0;
        if (*line == '\0' || strlen(line) >= PUZZLE_ID_CAPACITY ||
            !parse_signed_integer(first, 400, 3199, &rating) ||
            strlen(second) >= PUZZLE_FEN_CAPACITY ||
            strlen(third) >= PUZZLE_MOVES_CAPACITY ||
            !valid_puzzle_record(second, third)) {
            success = false;
            break;
        }
        for (const char *id_cursor = line; *id_cursor != '\0'; ++id_cursor) {
            const unsigned char value = (unsigned char)*id_cursor;
            if (!((value >= 'a' && value <= 'z') ||
                  (value >= 'A' && value <= 'Z') ||
                  (value >= '0' && value <= '9') || value == '_' || value == '-' || value == ':')) {
                success = false;
                break;
            }
        }
        if (!success) {
            break;
        }
        success = sqlite3_bind_text(insert, 1, line, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
            sqlite3_bind_int(insert, 2, rating) == SQLITE_OK &&
            sqlite3_bind_text(insert, 3, second, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
            sqlite3_bind_text(insert, 4, third, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
            sqlite3_step(insert) == SQLITE_DONE;
        if (success) {
            ++imported;
            success = sqlite3_reset(insert) == SQLITE_OK &&
                      sqlite3_clear_bindings(insert) == SQLITE_OK;
        }
    }
    if (ferror(file) != 0) {
        success = false;
    }
    (void)fclose(file);
    sqlite3_finalize(insert);
    if (success && imported == PUZZLE_CATALOG_COUNT) {
        success = sqlite3_exec(g_database, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
    } else {
        success = false;
    }
    if (!success) {
        (void)sqlite3_exec(g_database, "ROLLBACK", NULL, NULL, NULL);
        (void)fprintf(stderr, "Puzzle import failed after %d of %d rows\n",
                      imported, PUZZLE_CATALOG_COUNT);
        return false;
    }
    return true;
}

static bool database_initialize(const char *database_path,
                                const char *puzzle_path) {
    if (database_path == NULL || *database_path == '\0' ||
        puzzle_path == NULL || *puzzle_path == '\0') {
        return false;
    }
    if (sqlite3_open_v2(database_path, &g_database,
            SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
            NULL) != SQLITE_OK) {
        (void)fprintf(stderr, "Cannot open account/puzzle database: %s\n",
                      g_database != NULL ? sqlite3_errmsg(g_database) : "allocation error");
        if (g_database != NULL) {
            sqlite3_close(g_database);
            g_database = NULL;
        }
        return false;
    }
    (void)sqlite3_busy_timeout(g_database, 5000);
    const char *schema =
        "PRAGMA foreign_keys=ON;"
        "PRAGMA journal_mode=WAL;"
        "PRAGMA synchronous=NORMAL;"
        "CREATE TABLE IF NOT EXISTS accounts("
        "account_id INTEGER PRIMARY KEY,"
        "username TEXT NOT NULL COLLATE NOCASE UNIQUE,"
        "salt BLOB NOT NULL CHECK(length(salt)=16),"
        "password_hash BLOB NOT NULL CHECK(length(password_hash)=32),"
        "created_at INTEGER NOT NULL);"
        "CREATE TABLE IF NOT EXISTS firebase_identities("
        "firebase_uid TEXT PRIMARY KEY,"
        "account_id INTEGER NOT NULL UNIQUE REFERENCES accounts(account_id) "
        "ON DELETE CASCADE, created_at INTEGER NOT NULL);"
        "CREATE TABLE IF NOT EXISTS sessions("
        "token_hash BLOB PRIMARY KEY CHECK(length(token_hash)=32),"
        "account_id INTEGER NOT NULL REFERENCES accounts(account_id) ON DELETE CASCADE,"
        "created_at INTEGER NOT NULL, expires_at INTEGER NOT NULL);"
        "CREATE INDEX IF NOT EXISTS sessions_account_idx ON sessions(account_id);"
        "CREATE TABLE IF NOT EXISTS puzzles("
        "puzzle_id TEXT PRIMARY KEY, rating INTEGER NOT NULL,"
        "fen TEXT NOT NULL, moves TEXT NOT NULL);"
        "CREATE TABLE IF NOT EXISTS puzzle_progress("
        "account_id INTEGER NOT NULL REFERENCES accounts(account_id) ON DELETE CASCADE,"
        "utc_day TEXT NOT NULL, puzzle_id TEXT NOT NULL REFERENCES puzzles(puzzle_id),"
        "next_move_index INTEGER NOT NULL DEFAULT 0,"
        "attempt_count INTEGER NOT NULL DEFAULT 0,"
        "solved INTEGER NOT NULL DEFAULT 0 CHECK(solved IN (0,1)),"
        "created_at INTEGER NOT NULL, updated_at INTEGER NOT NULL,"
        "PRIMARY KEY(account_id, utc_day, puzzle_id));"
        "CREATE INDEX IF NOT EXISTS puzzle_progress_day_idx "
        "ON puzzle_progress(account_id, utc_day, solved);";
    char *error_message = NULL;
    const bool schema_ok = sqlite3_exec(g_database, schema, NULL, NULL,
                                        &error_message) == SQLITE_OK;
    if (!schema_ok) {
        (void)fprintf(stderr, "Database schema error: %s\n",
                      error_message != NULL ? error_message : sqlite3_errmsg(g_database));
        sqlite3_free(error_message);
        return false;
    }
    const bool import_ok = import_puzzle_catalog(puzzle_path);
    if (!import_ok) {
        (void)sqlite3_close(g_database);
        g_database = NULL;
    }
    return import_ok;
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

static void clear_voice_signals(GameRoom *room) {
    if (room != NULL) {
        memset(room->voice_signals, 0, sizeof(room->voice_signals));
        room->voice_signal_head = 0u;
        room->voice_signal_count = 0u;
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
    room->voice_signal_next_id = 1u;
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
    if (room->phase == ROOM_FINISHED) {
        clear_voice_signals(room);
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

static void handle_auth_register(int socket_fd, const char *request_body) {
    char username[ACCOUNT_USERNAME_MAX_LENGTH + 1u];
    char password[ACCOUNT_PASSWORD_MAX_LENGTH + 1u];
    if (!get_form_field(request_body, "username", username, sizeof(username)) ||
        !get_form_field(request_body, "password", password, sizeof(password)) ||
        !valid_username(username) || is_firebase_generated_username(username) ||
        !valid_password(password)) {
        send_response(socket_fd, 400, "Bad Request",
                      "ERR|USERNAME_OR_PASSWORD_INVALID");
        return;
    }
    unsigned char salt[16];
    unsigned char password_hash[32];
    if (!secure_random_bytes(salt, sizeof(salt)) ||
        !hash_account_password(password, salt, password_hash)) {
        send_response(socket_fd, 500, "Internal Server Error", "ERR|ACCOUNT_SETUP");
        return;
    }
    memset(password, 0, sizeof(password));

    char token[TOKEN_HEX_LENGTH + 1u] = "";
    sqlite3_int64 account_id = 0;
    pthread_mutex_lock(&g_database_mutex);
    bool success = sqlite3_exec(g_database, "BEGIN IMMEDIATE", NULL, NULL,
                                NULL) == SQLITE_OK;
    sqlite3_stmt *statement = NULL;
    if (success) {
        success = sqlite3_prepare_v2(g_database,
            "INSERT INTO accounts(username, salt, password_hash, created_at) "
            "VALUES(?1, ?2, ?3, ?4)", -1, &statement, NULL) == SQLITE_OK &&
            sqlite3_bind_text(statement, 1, username, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
            sqlite3_bind_blob(statement, 2, salt, (int)sizeof(salt),
                              SQLITE_TRANSIENT) == SQLITE_OK &&
            sqlite3_bind_blob(statement, 3, password_hash,
                              (int)sizeof(password_hash), SQLITE_TRANSIENT) == SQLITE_OK &&
            sqlite3_bind_int64(statement, 4, (sqlite3_int64)time(NULL)) == SQLITE_OK;
    }
    int insert_result = SQLITE_ERROR;
    if (success) {
        insert_result = sqlite3_step(statement);
        success = insert_result == SQLITE_DONE;
    }
    sqlite3_finalize(statement);
    statement = NULL;
    if (success) {
        account_id = sqlite3_last_insert_rowid(g_database);
        success = account_id > 0 && create_account_session_locked(account_id, token);
    }
    if (success) {
        success = sqlite3_exec(g_database, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
    } else {
        (void)sqlite3_exec(g_database, "ROLLBACK", NULL, NULL, NULL);
    }
    pthread_mutex_unlock(&g_database_mutex);
    memset(password_hash, 0, sizeof(password_hash));
    if (!success) {
        if (insert_result == SQLITE_CONSTRAINT_UNIQUE ||
            insert_result == SQLITE_CONSTRAINT_PRIMARYKEY ||
            insert_result == SQLITE_CONSTRAINT) {
            send_response(socket_fd, 409, "Conflict", "ERR|USERNAME_TAKEN");
        } else {
            send_response(socket_fd, 500, "Internal Server Error", "ERR|ACCOUNT_SETUP");
        }
        return;
    }
    char response[160];
    (void)snprintf(response, sizeof(response), "ACCOUNT|%s|%s", token, username);
    send_response(socket_fd, 200, "OK", response);
}

static void handle_auth_login(int socket_fd, const char *request_body) {
    char username[ACCOUNT_USERNAME_MAX_LENGTH + 1u];
    char password[ACCOUNT_PASSWORD_MAX_LENGTH + 1u];
    if (!get_form_field(request_body, "username", username, sizeof(username)) ||
        !get_form_field(request_body, "password", password, sizeof(password)) ||
        !valid_username(username) || password[0] == '\0' ||
        strlen(password) > ACCOUNT_PASSWORD_MAX_LENGTH) {
        send_response(socket_fd, 400, "Bad Request", "ERR|INVALID_CREDENTIALS");
        return;
    }
    unsigned char salt[16] = {0};
    unsigned char expected_hash[32] = {0};
    sqlite3_int64 account_id = 0;
    char stored_username[ACCOUNT_USERNAME_MAX_LENGTH + 1u] = "";
    pthread_mutex_lock(&g_database_mutex);
    sqlite3_stmt *statement = NULL;
    const bool prepared = sqlite3_prepare_v2(g_database,
        "SELECT account_id, username, salt, password_hash FROM accounts "
        "WHERE username = ?1 COLLATE NOCASE", -1, &statement, NULL) == SQLITE_OK &&
        sqlite3_bind_text(statement, 1, username, -1, SQLITE_TRANSIENT) == SQLITE_OK;
    bool found = false;
    if (prepared && sqlite3_step(statement) == SQLITE_ROW) {
        const void *stored_salt = sqlite3_column_blob(statement, 2);
        const void *stored_hash = sqlite3_column_blob(statement, 3);
        const int salt_length = sqlite3_column_bytes(statement, 2);
        const int hash_length = sqlite3_column_bytes(statement, 3);
        const unsigned char *stored_name = sqlite3_column_text(statement, 1);
        if (sqlite3_column_int64(statement, 0) > 0 &&
            stored_salt != NULL && salt_length == (int)sizeof(salt) &&
            stored_hash != NULL && hash_length == (int)sizeof(expected_hash) &&
            stored_name != NULL && strlen((const char *)stored_name) <=
                ACCOUNT_USERNAME_MAX_LENGTH) {
            account_id = sqlite3_column_int64(statement, 0);
            memcpy(salt, stored_salt, sizeof(salt));
            memcpy(expected_hash, stored_hash, sizeof(expected_hash));
            (void)snprintf(stored_username, sizeof(stored_username), "%s",
                           (const char *)stored_name);
            found = true;
        }
    }
    sqlite3_finalize(statement);
    pthread_mutex_unlock(&g_database_mutex);

    unsigned char actual_hash[32];
    const bool hash_ok = hash_account_password(password, salt, actual_hash);
    memset(password, 0, sizeof(password));
    const bool credentials_ok = hash_ok && found &&
        constant_time_equal(actual_hash, expected_hash, sizeof(actual_hash));
    memset(actual_hash, 0, sizeof(actual_hash));
    memset(expected_hash, 0, sizeof(expected_hash));
    if (!credentials_ok) {
        send_response(socket_fd, 401, "Unauthorized", "ERR|INVALID_CREDENTIALS");
        return;
    }

    char token[TOKEN_HEX_LENGTH + 1u] = "";
    pthread_mutex_lock(&g_database_mutex);
    const bool session_ok = create_account_session_locked(account_id, token);
    pthread_mutex_unlock(&g_database_mutex);
    if (!session_ok) {
        send_response(socket_fd, 500, "Internal Server Error", "ERR|ACCOUNT_SETUP");
        return;
    }
    char response[160];
    (void)snprintf(response, sizeof(response), "ACCOUNT|%s|%s", token,
                   stored_username);
    send_response(socket_fd, 200, "OK", response);
}

typedef enum {
    FIREBASE_VERIFY_OK = 0,
    FIREBASE_VERIFY_INVALID,
    FIREBASE_VERIFY_UNAVAILABLE,
    FIREBASE_VERIFY_NOT_CONFIGURED
} FirebaseVerificationStatus;

static bool valid_firebase_id_token(const char *token) {
    if (token == NULL) {
        return false;
    }
    const size_t length = strlen(token);
    if (length < 100u || length >= FIREBASE_ID_TOKEN_CAPACITY) {
        return false;
    }
    unsigned separators = 0u;
    for (size_t index = 0u; index < length; ++index) {
        const unsigned char value = (unsigned char)token[index];
        if (value == '.') {
            ++separators;
        } else if (!((value >= 'a' && value <= 'z') ||
                     (value >= 'A' && value <= 'Z') ||
                     (value >= '0' && value <= '9') || value == '_' ||
                     value == '-')) {
            return false;
        }
    }
    return separators == 2u;
}

static bool valid_firebase_api_key(const char *api_key) {
    if (api_key == NULL) {
        return false;
    }
    const size_t length = strlen(api_key);
    if (length < 20u || length > 128u) {
        return false;
    }
    for (size_t index = 0u; index < length; ++index) {
        const unsigned char value = (unsigned char)api_key[index];
        if (!((value >= 'a' && value <= 'z') ||
              (value >= 'A' && value <= 'Z') ||
              (value >= '0' && value <= '9') || value == '_' ||
              value == '-')) {
            return false;
        }
    }
    return true;
}

static size_t firebase_response_writer(char *data, size_t item_size,
                                       size_t item_count, void *context) {
    if (data == NULL || context == NULL ||
        (item_size != 0u && item_count > SIZE_MAX / item_size)) {
        return 0u;
    }
    const size_t length = item_size * item_count;
    FirebaseLookupResponse *response = (FirebaseLookupResponse *)context;
    if (length > sizeof(response->body) - 1u - response->length) {
        return 0u;
    }
    memcpy(response->body + response->length, data, length);
    response->length += length;
    response->body[response->length] = '\0';
    return length;
}

static bool json_string_field(const char *json, const char *field,
                              char *value, size_t value_capacity) {
    if (json == NULL || field == NULL || value == NULL || value_capacity == 0u) {
        return false;
    }
    char quoted_field[64];
    const int field_length = snprintf(quoted_field, sizeof(quoted_field),
                                      "\"%s\"", field);
    if (field_length <= 0 || (size_t)field_length >= sizeof(quoted_field)) {
        return false;
    }
    const char *cursor = strstr(json, quoted_field);
    if (cursor == NULL) {
        return false;
    }
    cursor += (size_t)field_length;
    while (isspace((unsigned char)*cursor)) {
        ++cursor;
    }
    if (*cursor++ != ':') {
        return false;
    }
    while (isspace((unsigned char)*cursor)) {
        ++cursor;
    }
    if (*cursor++ != '"') {
        return false;
    }
    size_t output = 0u;
    while (*cursor != '\0' && *cursor != '"') {
        const unsigned char character = (unsigned char)*cursor++;
        if (character < 0x20u || character == '\\' ||
            output + 1u >= value_capacity) {
            return false;
        }
        value[output++] = (char)character;
    }
    if (*cursor != '"' || output == 0u) {
        return false;
    }
    value[output] = '\0';
    return true;
}
static bool firebase_response_indicates_configuration_error(const char *body) {
    static const char *const error_codes[] = {
        "API_KEY_INVALID",
        "API_KEY_SERVICE_BLOCKED",
        "OPERATION_NOT_ALLOWED",
        "PROJECT_NOT_FOUND",
        "CONFIGURATION_NOT_FOUND"
    };
    if (body == NULL) {
        return false;
    }
    for (size_t index = 0u;
         index < sizeof(error_codes) / sizeof(error_codes[0]); ++index) {
        if (strstr(body, error_codes[index]) != NULL) {
            return true;
        }
    }
    return false;
}

static bool valid_firebase_uid(const char *uid) {
    if (uid == NULL) {
        return false;
    }
    const size_t length = strlen(uid);
    if (length == 0u || length >= FIREBASE_UID_CAPACITY) {
        return false;
    }
    for (size_t index = 0u; index < length; ++index) {
        const unsigned char value = (unsigned char)uid[index];
        if (!((value >= 'a' && value <= 'z') ||
              (value >= 'A' && value <= 'Z') ||
              (value >= '0' && value <= '9') || value == '_' ||
              value == '-')) {
            return false;
        }
    }
    return true;
}

static FirebaseVerificationStatus verify_firebase_id_token(
        const char *id_token, char firebase_uid[FIREBASE_UID_CAPACITY]) {
    const char *api_key = getenv("FIREBASE_WEB_API_KEY");
    if (!valid_firebase_api_key(api_key)) {
        return FIREBASE_VERIFY_NOT_CONFIGURED;
    }

    char url[512];
    const int url_length = snprintf(url, sizeof(url),
        "https://identitytoolkit.googleapis.com/v1/accounts:lookup?key=%s",
        api_key);
    if (url_length <= 0 || (size_t)url_length >= sizeof(url)) {
        return FIREBASE_VERIFY_NOT_CONFIGURED;
    }
    char request_body[FIREBASE_ID_TOKEN_CAPACITY + 32u];
    const int body_length = snprintf(request_body, sizeof(request_body),
                                     "{\"idToken\":\"%s\"}", id_token);
    if (body_length <= 0 || (size_t)body_length >= sizeof(request_body)) {
        memset(request_body, 0, sizeof(request_body));
        return FIREBASE_VERIFY_INVALID;
    }

    CURL *curl = curl_easy_init();
    if (curl == NULL) {
        memset(request_body, 0, sizeof(request_body));
        return FIREBASE_VERIFY_UNAVAILABLE;
    }
    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, "Content-Type: application/json");
    if (headers == NULL) {
        curl_easy_cleanup(curl);
        memset(request_body, 0, sizeof(request_body));
        return FIREBASE_VERIFY_UNAVAILABLE;
    }
    FirebaseLookupResponse response;
    memset(&response, 0, sizeof(response));
    CURLcode configured = curl_easy_setopt(curl, CURLOPT_URL, url);
    if (configured == CURLE_OK) {
        configured = curl_easy_setopt(curl, CURLOPT_POST, 1L);
    }
    if (configured == CURLE_OK) {
        configured = curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request_body);
    }
    if (configured == CURLE_OK) {
        configured = curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE,
                                      (long)body_length);
    }
    if (configured == CURLE_OK) {
        configured = curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    }
    if (configured == CURLE_OK) {
        configured = curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION,
                                      firebase_response_writer);
    }
    if (configured == CURLE_OK) {
        configured = curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    }
    if (configured == CURLE_OK) {
        configured = curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 5000L);
    }
    if (configured == CURLE_OK) {
        configured = curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 10000L);
    }
    if (configured == CURLE_OK) {
        configured = curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    }
    if (configured == CURLE_OK) {
        configured = curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    }
    if (configured == CURLE_OK) {
        configured = curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    }
    if (configured == CURLE_OK) {
        configured = curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    }
    if (configured == CURLE_OK) {
        configured = curl_easy_setopt(curl, CURLOPT_USERAGENT,
                                      "KnightForge-C/1.0");
    }

    CURLcode result = configured;
    long http_status = 0L;
    if (configured == CURLE_OK) {
        result = curl_easy_perform(curl);
        if (result == CURLE_OK) {
            (void)curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_status);
        }
    }
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    memset(request_body, 0, sizeof(request_body));

    FirebaseVerificationStatus verification = FIREBASE_VERIFY_UNAVAILABLE;
    if (result == CURLE_OK &&
        firebase_response_indicates_configuration_error(response.body)) {
        verification = FIREBASE_VERIFY_NOT_CONFIGURED;
    } else if (result == CURLE_OK && http_status == 200L) {
        verification = json_string_field(response.body, "localId", firebase_uid,
                                         FIREBASE_UID_CAPACITY) &&
            valid_firebase_uid(firebase_uid)
                ? FIREBASE_VERIFY_OK : FIREBASE_VERIFY_INVALID;
    } else if (result == CURLE_OK &&
               (http_status == 400L || http_status == 401L)) {
        verification = FIREBASE_VERIFY_INVALID;
    } else if (result == CURLE_OK && http_status == 403L) {
        verification = FIREBASE_VERIFY_NOT_CONFIGURED;
    }
    memset(response.body, 0, sizeof(response.body));
    response.length = 0u;
    return verification;
}

static bool firebase_account_username(
        const char *firebase_uid,
        char username[ACCOUNT_USERNAME_MAX_LENGTH + 1u]) {
    static const char hex[] = "0123456789abcdef";
    unsigned char digest[32];
    if (!sha256_bytes(firebase_uid, strlen(firebase_uid), digest)) {
        return false;
    }
    username[0] = 'g';
    username[1] = '_';
    for (size_t index = 0u; index < 11u; ++index) {
        username[2u + index * 2u] = hex[digest[index] >> 4u];
        username[3u + index * 2u] = hex[digest[index] & 0x0fu];
    }
    username[ACCOUNT_USERNAME_MAX_LENGTH] = '\0';
    memset(digest, 0, sizeof(digest));
    return true;
}

static bool get_or_create_firebase_account_locked(
        const char *firebase_uid, sqlite3_int64 *account_id,
        char username[ACCOUNT_USERNAME_MAX_LENGTH + 1u]) {
    if (firebase_uid == NULL || account_id == NULL || username == NULL ||
        !valid_firebase_uid(firebase_uid) ||
        !firebase_account_username(firebase_uid, username)) {
        return false;
    }

    sqlite3_stmt *statement = NULL;
    if (sqlite3_prepare_v2(g_database,
            "SELECT account_id FROM firebase_identities WHERE firebase_uid = ?1",
            -1, &statement, NULL) != SQLITE_OK ||
        sqlite3_bind_text(statement, 1, firebase_uid, -1, SQLITE_TRANSIENT) !=
            SQLITE_OK) {
        sqlite3_finalize(statement);
        return false;
    }
    const int lookup_result = sqlite3_step(statement);
    if (lookup_result == SQLITE_ROW) {
        *account_id = sqlite3_column_int64(statement, 0);
        sqlite3_finalize(statement);
        return *account_id > 0;
    }
    sqlite3_finalize(statement);
    if (lookup_result != SQLITE_DONE) {
        return false;
    }

    unsigned char salt[16];
    unsigned char password_hash[32];
    if (!secure_random_bytes(salt, sizeof(salt)) ||
        !secure_random_bytes(password_hash, sizeof(password_hash))) {
        memset(salt, 0, sizeof(salt));
        memset(password_hash, 0, sizeof(password_hash));
        return false;
    }
    const sqlite3_int64 now = (sqlite3_int64)time(NULL);
    bool success = sqlite3_prepare_v2(g_database,
        "INSERT INTO accounts(username, salt, password_hash, created_at) "
        "VALUES(?1, ?2, ?3, ?4)", -1, &statement, NULL) == SQLITE_OK &&
        sqlite3_bind_text(statement, 1, username, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_bind_blob(statement, 2, salt, (int)sizeof(salt),
                          SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_bind_blob(statement, 3, password_hash,
                          (int)sizeof(password_hash), SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_bind_int64(statement, 4, now) == SQLITE_OK &&
        sqlite3_step(statement) == SQLITE_DONE;
    sqlite3_finalize(statement);
    statement = NULL;
    if (success) {
        *account_id = sqlite3_last_insert_rowid(g_database);
        success = *account_id > 0;
    }
    if (success) {
        success = sqlite3_prepare_v2(g_database,
            "INSERT INTO firebase_identities(firebase_uid, account_id, created_at) "
            "VALUES(?1, ?2, ?3)", -1, &statement, NULL) == SQLITE_OK &&
            sqlite3_bind_text(statement, 1, firebase_uid, -1,
                              SQLITE_TRANSIENT) == SQLITE_OK &&
            sqlite3_bind_int64(statement, 2, *account_id) == SQLITE_OK &&
            sqlite3_bind_int64(statement, 3, now) == SQLITE_OK &&
            sqlite3_step(statement) == SQLITE_DONE;
        sqlite3_finalize(statement);
    }
    memset(salt, 0, sizeof(salt));
    memset(password_hash, 0, sizeof(password_hash));
    return success;
}

static void handle_auth_firebase(int socket_fd, const char *request_body) {
    char id_token[FIREBASE_ID_TOKEN_CAPACITY];
    if (!get_form_field(request_body, "id_token", id_token, sizeof(id_token)) ||
        !valid_firebase_id_token(id_token)) {
        memset(id_token, 0, sizeof(id_token));
        send_response(socket_fd, 400, "Bad Request", "ERR|INVALID_FIREBASE_TOKEN");
        return;
    }

    char firebase_uid[FIREBASE_UID_CAPACITY];
    const FirebaseVerificationStatus verification =
        verify_firebase_id_token(id_token, firebase_uid);
    memset(id_token, 0, sizeof(id_token));
    if (verification == FIREBASE_VERIFY_NOT_CONFIGURED) {
        send_response(socket_fd, 503, "Service Unavailable",
                      "ERR|FIREBASE_NOT_CONFIGURED");
        return;
    }
    if (verification == FIREBASE_VERIFY_INVALID) {
        send_response(socket_fd, 401, "Unauthorized", "ERR|INVALID_FIREBASE_TOKEN");
        return;
    }
    if (verification != FIREBASE_VERIFY_OK) {
        send_response(socket_fd, 503, "Service Unavailable",
                      "ERR|FIREBASE_UNAVAILABLE");
        return;
    }

    char username[ACCOUNT_USERNAME_MAX_LENGTH + 1u];
    char token[TOKEN_HEX_LENGTH + 1u] = "";
    sqlite3_int64 account_id = 0;
    pthread_mutex_lock(&g_database_mutex);
    bool success = sqlite3_exec(g_database, "BEGIN IMMEDIATE", NULL, NULL,
                                NULL) == SQLITE_OK;
    if (success) {
        success = get_or_create_firebase_account_locked(firebase_uid,
                                                        &account_id, username);
    }
    if (success) {
        success = create_account_session_locked(account_id, token);
    }
    if (success) {
        success = sqlite3_exec(g_database, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
    }
    if (!success) {
        (void)sqlite3_exec(g_database, "ROLLBACK", NULL, NULL, NULL);
    }
    pthread_mutex_unlock(&g_database_mutex);
    memset(firebase_uid, 0, sizeof(firebase_uid));
    if (!success) {
        send_response(socket_fd, 500, "Internal Server Error", "ERR|ACCOUNT_SETUP");
        return;
    }
    char response[160];
    (void)snprintf(response, sizeof(response), "ACCOUNT|%s|%s", token, username);
    send_response(socket_fd, 200, "OK", response);
}

static void handle_auth_logout(int socket_fd, const char *request_body) {
    char token[TOKEN_HEX_LENGTH + 1u];
    if (!get_form_field(request_body, "account_token", token, sizeof(token)) ||
        !valid_token(token)) {
        send_response(socket_fd, 400, "Bad Request", "ERR|INVALID_TOKEN");
        return;
    }
    unsigned char token_hash[32];
    if (!sha256_bytes(token, strlen(token), token_hash)) {
        send_response(socket_fd, 500, "Internal Server Error", "ERR|LOGOUT_FAILED");
        return;
    }
    pthread_mutex_lock(&g_database_mutex);
    sqlite3_stmt *statement = NULL;
    const bool deleted = sqlite3_prepare_v2(g_database,
        "DELETE FROM sessions WHERE token_hash = ?1", -1, &statement, NULL) ==
        SQLITE_OK && sqlite3_bind_blob(statement, 1, token_hash,
        (int)sizeof(token_hash), SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_step(statement) == SQLITE_DONE;
    sqlite3_finalize(statement);
    pthread_mutex_unlock(&g_database_mutex);
    send_response(socket_fd, deleted ? 200 : 500,
                  deleted ? "OK" : "Internal Server Error",
                  deleted ? "OK" : "ERR|LOGOUT_FAILED");
}

static bool puzzle_usage_locked(sqlite3_int64 account_id, const char *day,
                                int *used) {
    sqlite3_stmt *statement = NULL;
    if (day == NULL || used == NULL || sqlite3_prepare_v2(g_database,
        "SELECT COUNT(*) FROM puzzle_progress WHERE account_id = ?1 "
        "AND utc_day = ?2 AND solved = 1", -1, &statement, NULL) != SQLITE_OK) {
        return false;
    }
    const bool success = sqlite3_bind_int64(statement, 1, account_id) == SQLITE_OK &&
        sqlite3_bind_text(statement, 2, day, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_step(statement) == SQLITE_ROW;
    if (success) {
        *used = sqlite3_column_int(statement, 0);
    }
    sqlite3_finalize(statement);
    return success;
}

static bool format_puzzle_position(const char *initial_fen, const char *move_text,
                                   int next_move_index,
                                   char output[PUZZLE_FEN_CAPACITY]) {
    ChessPosition position;
    char moves[256][6];
    size_t count = 0u;
    if (next_move_index < 0 || !chess_position_from_fen(initial_fen, &position) ||
        !split_puzzle_moves(move_text, moves,
                            sizeof(moves) / sizeof(moves[0]), &count) ||
        (size_t)next_move_index > count) {
        return false;
    }
    for (int i = 0; i < next_move_index; ++i) {
        if (!apply_uci_move(&position, moves[i])) {
            return false;
        }
    }
    return chess_position_to_fen(&position, output, PUZZLE_FEN_CAPACITY);
}

static void handle_puzzle_status(int socket_fd, const char *request_body) {
    char token[TOKEN_HEX_LENGTH + 1u];
    sqlite3_int64 account_id = 0;
    if (!get_form_field(request_body, "account_token", token, sizeof(token)) ||
        !resolve_account_id(token, &account_id)) {
        send_response(socket_fd, 401, "Unauthorized", "ERR|LOGIN_REQUIRED");
        return;
    }
    const time_t now = time(NULL);
    char day[11];
    time_t reset_at = 0;
    int used = 0;
    if (!format_utc_day(now, day, &reset_at)) {
        send_response(socket_fd, 500, "Internal Server Error", "ERR|CLOCK");
        return;
    }
    pthread_mutex_lock(&g_database_mutex);
    const bool success = puzzle_usage_locked(account_id, day, &used);
    pthread_mutex_unlock(&g_database_mutex);
    if (!success) {
        send_response(socket_fd, 500, "Internal Server Error", "ERR|PUZZLE_STATUS");
        return;
    }
    char response[128];
    (void)snprintf(response, sizeof(response), "PUZZLE_STATUS|%d|%d|%lld",
                   used, PUZZLES_PER_DAY, (long long)reset_at);
    send_response(socket_fd, 200, "OK", response);
}

static void handle_puzzle_next(int socket_fd, const char *request_body) {
    char token[TOKEN_HEX_LENGTH + 1u];
    sqlite3_int64 account_id = 0;
    if (!get_form_field(request_body, "account_token", token, sizeof(token)) ||
        !resolve_account_id(token, &account_id)) {
        send_response(socket_fd, 401, "Unauthorized", "ERR|LOGIN_REQUIRED");
        return;
    }
    const time_t now = time(NULL);
    char day[11];
    time_t reset_at = 0;
    if (!format_utc_day(now, day, &reset_at)) {
        send_response(socket_fd, 500, "Internal Server Error", "ERR|CLOCK");
        return;
    }
    char puzzle_id[PUZZLE_ID_CAPACITY] = "";
    char fen[PUZZLE_FEN_CAPACITY] = "";
    char moves_text[PUZZLE_MOVES_CAPACITY] = "";
    int rating = 0;
    int next_move_index = 0;
    int used = 0;
    bool success = true;
    bool found = false;
    pthread_mutex_lock(&g_database_mutex);
    success = puzzle_usage_locked(account_id, day, &used);
    if (success && used >= PUZZLES_PER_DAY) {
        pthread_mutex_unlock(&g_database_mutex);
        char response[128];
        (void)snprintf(response, sizeof(response), "ERR|DAILY_LIMIT|%d|%d|%lld",
                       used, PUZZLES_PER_DAY, (long long)reset_at);
        send_response(socket_fd, 429, "Too Many Requests", response);
        return;
    }

    sqlite3_stmt *statement = NULL;
    if (success && sqlite3_prepare_v2(g_database,
        "SELECT p.puzzle_id, p.rating, p.fen, p.moves, pr.next_move_index "
        "FROM puzzle_progress AS pr JOIN puzzles AS p ON p.puzzle_id = pr.puzzle_id "
        "WHERE pr.account_id = ?1 AND pr.utc_day = ?2 AND pr.solved = 0 "
        "ORDER BY pr.updated_at DESC LIMIT 1", -1, &statement, NULL) != SQLITE_OK) {
        success = false;
    }
    if (success) {
        success = sqlite3_bind_int64(statement, 1, account_id) == SQLITE_OK &&
            sqlite3_bind_text(statement, 2, day, -1, SQLITE_TRANSIENT) == SQLITE_OK;
    }
    int step_result = success ? sqlite3_step(statement) : SQLITE_ERROR;
    if (step_result == SQLITE_ROW) {
        const unsigned char *id = sqlite3_column_text(statement, 0);
        const unsigned char *initial_fen = sqlite3_column_text(statement, 2);
        const unsigned char *moves = sqlite3_column_text(statement, 3);
        if (id == NULL || initial_fen == NULL || moves == NULL ||
            strlen((const char *)id) >= sizeof(puzzle_id) ||
            strlen((const char *)initial_fen) >= sizeof(fen) ||
            strlen((const char *)moves) >= sizeof(moves_text)) {
            success = false;
        } else {
            (void)snprintf(puzzle_id, sizeof(puzzle_id), "%s", (const char *)id);
            (void)snprintf(fen, sizeof(fen), "%s", (const char *)initial_fen);
            (void)snprintf(moves_text, sizeof(moves_text), "%s", (const char *)moves);
            rating = sqlite3_column_int(statement, 1);
            next_move_index = sqlite3_column_int(statement, 4);
            found = true;
        }
    } else if (step_result == SQLITE_DONE) {
        sqlite3_finalize(statement);
        statement = NULL;
        if (success && sqlite3_prepare_v2(g_database,
            "SELECT puzzle_id, rating, fen, moves FROM puzzles AS p "
            "WHERE NOT EXISTS (SELECT 1 FROM puzzle_progress AS pr "
            "WHERE pr.account_id = ?1 AND pr.puzzle_id = p.puzzle_id) "
            "ORDER BY RANDOM() LIMIT 1", -1, &statement, NULL) != SQLITE_OK) {
            success = false;
        }
        if (success) {
            success = sqlite3_bind_int64(statement, 1, account_id) == SQLITE_OK;
        }
        step_result = success ? sqlite3_step(statement) : SQLITE_ERROR;
        if (step_result == SQLITE_ROW) {
            const unsigned char *id = sqlite3_column_text(statement, 0);
            const unsigned char *initial_fen = sqlite3_column_text(statement, 2);
            const unsigned char *moves = sqlite3_column_text(statement, 3);
            if (id == NULL || initial_fen == NULL || moves == NULL ||
                strlen((const char *)id) >= sizeof(puzzle_id) ||
                strlen((const char *)initial_fen) >= sizeof(fen) ||
                strlen((const char *)moves) >= sizeof(moves_text)) {
                success = false;
            } else {
                (void)snprintf(puzzle_id, sizeof(puzzle_id), "%s", (const char *)id);
                (void)snprintf(fen, sizeof(fen), "%s", (const char *)initial_fen);
                (void)snprintf(moves_text, sizeof(moves_text), "%s", (const char *)moves);
                rating = sqlite3_column_int(statement, 1);
                found = true;
            }
        } else if (step_result != SQLITE_DONE) {
            success = false;
        }
    } else {
        success = false;
    }
    sqlite3_finalize(statement);

    if (success && found && next_move_index == 0) {
        sqlite3_stmt *insert = NULL;
        success = sqlite3_prepare_v2(g_database,
            "INSERT INTO puzzle_progress(account_id, utc_day, puzzle_id, "
            "next_move_index, attempt_count, solved, created_at, updated_at) "
            "VALUES(?1, ?2, ?3, 0, 0, 0, ?4, ?4) ON CONFLICT(account_id, utc_day, puzzle_id) "
            "DO NOTHING", -1, &insert, NULL) == SQLITE_OK &&
            sqlite3_bind_int64(insert, 1, account_id) == SQLITE_OK &&
            sqlite3_bind_text(insert, 2, day, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
            sqlite3_bind_text(insert, 3, puzzle_id, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
            sqlite3_bind_int64(insert, 4, (sqlite3_int64)now) == SQLITE_OK &&
            sqlite3_step(insert) == SQLITE_DONE;
        sqlite3_finalize(insert);
    }
    char player_fen[PUZZLE_FEN_CAPACITY];
    if (success && found) {
        success = format_puzzle_position(fen, moves_text, next_move_index,
                                         player_fen);
    }
    pthread_mutex_unlock(&g_database_mutex);
    if (!success) {
        send_response(socket_fd, 500, "Internal Server Error", "ERR|PUZZLE_UNAVAILABLE");
        return;
    }
    if (!found) {
        send_response(socket_fd, 503, "Service Unavailable", "ERR|PUZZLE_CATALOG_EXHAUSTED");
        return;
    }
    char response[512];
    (void)snprintf(response, sizeof(response), "PUZZLE|%s|%d|%s|%d|%d",
                   puzzle_id, rating, player_fen, used, PUZZLES_PER_DAY);
    send_response(socket_fd, 200, "OK", response);
}

static void handle_puzzle_move(int socket_fd, const char *request_body) {
    char token[TOKEN_HEX_LENGTH + 1u];
    char puzzle_id[PUZZLE_ID_CAPACITY];
    char user_move[6];
    ChessMove parsed_move;
    sqlite3_int64 account_id = 0;
    if (!get_form_field(request_body, "account_token", token, sizeof(token)) ||
        !resolve_account_id(token, &account_id)) {
        send_response(socket_fd, 401, "Unauthorized", "ERR|LOGIN_REQUIRED");
        return;
    }
    if (!get_form_field(request_body, "puzzle", puzzle_id, sizeof(puzzle_id)) ||
        !get_form_field(request_body, "move", user_move, sizeof(user_move)) ||
        !parse_uci_move_text(user_move, &parsed_move)) {
        send_response(socket_fd, 400, "Bad Request", "ERR|INVALID_PUZZLE_MOVE");
        return;
    }
    for (const char *cursor = puzzle_id; *cursor != '\0'; ++cursor) {
        const unsigned char value = (unsigned char)*cursor;
        if (!((value >= 'a' && value <= 'z') ||
              (value >= 'A' && value <= 'Z') ||
              (value >= '0' && value <= '9') || value == '_' || value == '-' ||
              value == ':')) {
            send_response(socket_fd, 400, "Bad Request", "ERR|INVALID_PUZZLE_MOVE");
            return;
        }
    }
    if (puzzle_id[0] == '\0') {
        send_response(socket_fd, 400, "Bad Request", "ERR|INVALID_PUZZLE_MOVE");
        return;
    }

    const time_t now = time(NULL);
    char day[11];
    if (!format_utc_day(now, day, NULL)) {
        send_response(socket_fd, 500, "Internal Server Error", "ERR|CLOCK");
        return;
    }
    char move_text[PUZZLE_MOVES_CAPACITY] = "";
    int next_move_index = 0;
    bool success = true;
    pthread_mutex_lock(&g_database_mutex);
    sqlite3_stmt *statement = NULL;
    if (sqlite3_prepare_v2(g_database,
        "SELECT p.moves, pr.next_move_index FROM puzzle_progress AS pr "
        "JOIN puzzles AS p ON p.puzzle_id = pr.puzzle_id "
        "WHERE pr.account_id = ?1 AND pr.utc_day = ?2 AND pr.puzzle_id = ?3 "
        "AND pr.solved = 0", -1, &statement, NULL) != SQLITE_OK ||
        sqlite3_bind_int64(statement, 1, account_id) != SQLITE_OK ||
        sqlite3_bind_text(statement, 2, day, -1, SQLITE_TRANSIENT) != SQLITE_OK ||
        sqlite3_bind_text(statement, 3, puzzle_id, -1, SQLITE_TRANSIENT) != SQLITE_OK) {
        success = false;
    }
    if (success && sqlite3_step(statement) == SQLITE_ROW) {
        const unsigned char *moves = sqlite3_column_text(statement, 0);
        if (moves == NULL || strlen((const char *)moves) >= sizeof(move_text)) {
            success = false;
        } else {
            (void)snprintf(move_text, sizeof(move_text), "%s", (const char *)moves);
            next_move_index = sqlite3_column_int(statement, 1);
        }
    } else if (success) {
        success = false;
    }
    sqlite3_finalize(statement);
    statement = NULL;

    char moves[256][6];
    size_t move_count = 0u;
    if (success) {
        success = split_puzzle_moves(move_text, moves,
            sizeof(moves) / sizeof(moves[0]), &move_count) &&
            next_move_index >= 0 && (size_t)next_move_index < move_count;
    }
    bool correct = success && strcmp(user_move, moves[next_move_index]) == 0;
    bool solved = false;
    char reply[6] = "-";
    int used = 0;
    if (correct) {
        ++next_move_index;
        if ((size_t)next_move_index < move_count) {
            (void)snprintf(reply, sizeof(reply), "%s", moves[next_move_index]);
            ++next_move_index;
        }
        solved = (size_t)next_move_index >= move_count;
    }
    if (success) {
        success = sqlite3_prepare_v2(g_database,
            "UPDATE puzzle_progress SET next_move_index = ?1, "
            "attempt_count = attempt_count + 1, solved = ?2, updated_at = ?3 "
            "WHERE account_id = ?4 AND utc_day = ?5 AND puzzle_id = ?6 AND solved = 0",
            -1, &statement, NULL) == SQLITE_OK &&
            sqlite3_bind_int(statement, 1, next_move_index) == SQLITE_OK &&
            sqlite3_bind_int(statement, 2, solved ? 1 : 0) == SQLITE_OK &&
            sqlite3_bind_int64(statement, 3, (sqlite3_int64)now) == SQLITE_OK &&
            sqlite3_bind_int64(statement, 4, account_id) == SQLITE_OK &&
            sqlite3_bind_text(statement, 5, day, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
            sqlite3_bind_text(statement, 6, puzzle_id, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
            sqlite3_step(statement) == SQLITE_DONE && sqlite3_changes(g_database) == 1;
        sqlite3_finalize(statement);
        statement = NULL;
    }
    if (success) {
        success = puzzle_usage_locked(account_id, day, &used);
    }
    pthread_mutex_unlock(&g_database_mutex);
    if (!success) {
        send_response(socket_fd, 409, "Conflict", "ERR|PUZZLE_NOT_ACTIVE");
        return;
    }
    char response[128];
    (void)snprintf(response, sizeof(response), "PUZZLE_MOVE|%s|%s|%d|%d|%d",
                   correct ? "CORRECT" : "WRONG", reply,
                   solved ? 1 : 0, used, PUZZLES_PER_DAY);
    send_response(socket_fd, 200, "OK", response);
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
        clear_voice_signals(room);
        if (room->sequence < UINT64_MAX) {
            ++room->sequence;
        }
    }
    pthread_mutex_unlock(&g_rooms_mutex);
    send_response(socket_fd, 200, "OK", "OK");
}

static void handle_voice_config(int socket_fd, const char *request_body) {
    char token[TOKEN_HEX_LENGTH + 1u];
    char stun_uri[256];
    char turn_uris[512];
    char username[128];
    char credential[128];
    char body[1200];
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
    if (room->phase != ROOM_ACTIVE) {
        pthread_mutex_unlock(&g_rooms_mutex);
        send_response(socket_fd, 409, "Conflict", "ERR|GAME_NOT_ACTIVE");
        return;
    }
    if (!create_turn_credentials(room, seat, stun_uri, sizeof(stun_uri),
                                 turn_uris, sizeof(turn_uris), username,
                                 sizeof(username), credential, sizeof(credential))) {
        pthread_mutex_unlock(&g_rooms_mutex);
        send_response(socket_fd, 503, "Service Unavailable",
                      "ERR|VOICE_UNAVAILABLE");
        return;
    }
    room->last_activity = time(NULL);
    (void)snprintf(body, sizeof(body), "VOICE_CONFIG|%s|%s|%s|%s",
                   stun_uri, turn_uris, username, credential);
    pthread_mutex_unlock(&g_rooms_mutex);
    send_response(socket_fd, 200, "OK", body);
}

static void handle_voice_send(int socket_fd, const char *request_body) {
    char token[TOKEN_HEX_LENGTH + 1u];
    char call_id[VOICE_CALL_ID_LENGTH + 1u];
    char kind[16];
    char payload[VOICE_SIGNAL_PAYLOAD_CAPACITY];
    char response[64];
    if (!get_form_field(request_body, "token", token, sizeof(token)) ||
        !valid_token(token) ||
        !get_form_field(request_body, "call", call_id, sizeof(call_id)) ||
        !valid_voice_call_id(call_id) ||
        !get_form_field(request_body, "kind", kind, sizeof(kind)) ||
        !valid_voice_kind(kind) ||
        !get_form_field(request_body, "data", payload, sizeof(payload)) ||
        !valid_base64_payload(payload) ||
        (strcmp(kind, "bye") != 0 && payload[0] == '\0')) {
        send_response(socket_fd, 400, "Bad Request", "ERR|INVALID_VOICE_SIGNAL");
        return;
    }

    pthread_mutex_lock(&g_rooms_mutex);
    const time_t now = time(NULL);
    prune_rooms_locked(now);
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
    if (room->voice_signal_window_start[seat] == 0 ||
        difftime(now, room->voice_signal_window_start[seat]) >= 60.0) {
        room->voice_signal_window_start[seat] = now;
        room->voice_signal_attempts[seat] = 0u;
    }
    if (room->voice_signal_attempts[seat] >= 120u) {
        pthread_mutex_unlock(&g_rooms_mutex);
        send_response(socket_fd, 429, "Too Many Requests", "ERR|TRY_LATER");
        return;
    }
    ++room->voice_signal_attempts[seat];
    if (room->voice_signal_next_id == 0u ||
        room->voice_signal_next_id == UINT64_MAX) {
        pthread_mutex_unlock(&g_rooms_mutex);
        send_response(socket_fd, 503, "Service Unavailable", "ERR|VOICE_BUSY");
        return;
    }
    size_t index = 0u;
    if (room->voice_signal_count < VOICE_SIGNAL_CAPACITY) {
        index = (room->voice_signal_head + room->voice_signal_count) %
                VOICE_SIGNAL_CAPACITY;
        ++room->voice_signal_count;
    } else {
        index = room->voice_signal_head;
        room->voice_signal_head = (room->voice_signal_head + 1u) %
                                  VOICE_SIGNAL_CAPACITY;
    }
    VoiceSignal *signal = &room->voice_signals[index];
    memset(signal, 0, sizeof(*signal));
    signal->id = room->voice_signal_next_id++;
    signal->sender_seat = seat;
    (void)snprintf(signal->call_id, sizeof(signal->call_id), "%s", call_id);
    (void)snprintf(signal->kind, sizeof(signal->kind), "%s", kind);
    (void)snprintf(signal->payload, sizeof(signal->payload), "%s", payload);
    room->last_activity = now;
    (void)snprintf(response, sizeof(response), "OK|%llu",
                   (unsigned long long)signal->id);
    pthread_mutex_unlock(&g_rooms_mutex);
    send_response(socket_fd, 200, "OK", response);
}

static void handle_voice_poll(int socket_fd, const char *request_body) {
    char token[TOKEN_HEX_LENGTH + 1u];
    char after_text[32];
    uint64_t after_id = 0u;
    if (!get_form_field(request_body, "token", token, sizeof(token)) ||
        !valid_token(token) ||
        !get_form_field(request_body, "after", after_text, sizeof(after_text)) ||
        !parse_unsigned_64(after_text, &after_id)) {
        send_response(socket_fd, 400, "Bad Request", "ERR|INVALID_VOICE_POLL");
        return;
    }

    char body[VOICE_SIGNAL_PAYLOAD_CAPACITY + 128u];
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
    const uint64_t latest_id = room->voice_signal_next_id - 1u;
    if (after_id > latest_id) {
        pthread_mutex_unlock(&g_rooms_mutex);
        send_response(socket_fd, 400, "Bad Request", "ERR|INVALID_VOICE_CURSOR");
        return;
    }
    bool found = false;
    for (size_t offset = 0u; offset < room->voice_signal_count; ++offset) {
        const size_t index = (room->voice_signal_head + offset) %
                             VOICE_SIGNAL_CAPACITY;
        const VoiceSignal *signal = &room->voice_signals[index];
        if (signal->id > after_id && signal->sender_seat != seat) {
            (void)snprintf(body, sizeof(body), "VOICE|%llu|%d|%s|%s|%s",
                           (unsigned long long)signal->id,
                           signal->sender_seat, signal->call_id,
                           signal->kind, signal->payload);
            found = true;
            break;
        }
    }
    if (!found) {
        (void)snprintf(body, sizeof(body), "EMPTY|%llu",
                       (unsigned long long)latest_id);
    }
    room->last_activity = time(NULL);
    pthread_mutex_unlock(&g_rooms_mutex);
    send_response(socket_fd, 200, "OK", body);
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
               strcmp(path, "/api/auth/register") == 0) {
        handle_auth_register(socket_fd, request->body);
    } else if (strcmp(request->method, "POST") == 0 &&
               strcmp(path, "/api/auth/login") == 0) {
        handle_auth_login(socket_fd, request->body);
    } else if (strcmp(request->method, "POST") == 0 &&
               strcmp(path, "/api/auth/firebase") == 0) {
        handle_auth_firebase(socket_fd, request->body);
    } else if (strcmp(request->method, "POST") == 0 &&
               strcmp(path, "/api/auth/logout") == 0) {
        handle_auth_logout(socket_fd, request->body);
    } else if (strcmp(request->method, "POST") == 0 &&
               strcmp(path, "/api/puzzles/status") == 0) {
        handle_puzzle_status(socket_fd, request->body);
    } else if (strcmp(request->method, "POST") == 0 &&
               strcmp(path, "/api/puzzles/next") == 0) {
        handle_puzzle_next(socket_fd, request->body);
    } else if (strcmp(request->method, "POST") == 0 &&
               strcmp(path, "/api/puzzles/move") == 0) {
        handle_puzzle_move(socket_fd, request->body);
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
    } else if (strcmp(request->method, "POST") == 0 &&
               strcmp(path, "/api/voice/config") == 0) {
        handle_voice_config(socket_fd, request->body);
    } else if (strcmp(request->method, "POST") == 0 &&
               strcmp(path, "/api/voice/send") == 0) {
        handle_voice_send(socket_fd, request->body);
    } else if (strcmp(request->method, "POST") == 0 &&
               strcmp(path, "/api/voice/poll") == 0) {
        handle_voice_poll(socket_fd, request->body);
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
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        (void)fprintf(stderr, "Firebase HTTPS client initialization failed\n");
        return EXIT_FAILURE;
    }
    (void)umask(0077);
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
    const char *database_path = getenv("CHESS_DB_PATH");
    if (database_path == NULL || *database_path == '\0') {
        database_path = "./knightforge.sqlite3";
    }
    const char *puzzle_path = getenv("CHESS_PUZZLE_FILE");
    if (puzzle_path == NULL || *puzzle_path == '\0') {
        puzzle_path = "server/data/puzzles.tsv";
    }
    if (!database_initialize(database_path, puzzle_path)) {
        (void)fprintf(stderr, "Account database or 3,000-puzzle catalog initialization failed\n");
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
