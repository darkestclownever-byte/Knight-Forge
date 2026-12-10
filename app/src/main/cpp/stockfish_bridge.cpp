#include "stockfish_bridge.h"

#include <algorithm>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

#include <jni.h>

#include "attacks.h"
#include "engine.h"
#include "position.h"
#include "tune.h"

namespace {

struct SearchRequest {
    std::string fen;
    int elo;
    std::uint64_t request_id;
};

std::mutex engine_mutex;
std::condition_variable engine_condition;
std::once_flag stockfish_tables_once;
std::thread engine_thread;
std::optional<SearchRequest> pending_request;
bool initialization_started = false;
bool engine_ready = false;
bool stop_requested = false;
std::filesystem::path engine_directory;

void report_status(bool ready, const char *message) {
    knightforge_on_stockfish_status(ready ? 1 : 0, message);
}

void set_engine_option(Stockfish::Engine &engine, const char *name,
                       const std::string &value) {
    if (engine.get_options().count(name) == 0u) {
        throw std::runtime_error("Required Stockfish UCI option is unavailable");
    }
    std::istringstream command(std::string("name ") + name + " value " + value);
    engine.get_options().setoption(command);
}

void run_engine_worker() {
    try {
        const std::filesystem::path network_file =
            engine_directory / "nn-1a298aa575a0.nnue";
        std::error_code file_error;
        const bool network_is_file =
            std::filesystem::is_regular_file(network_file, file_error);
        if (file_error || !network_is_file) {
            report_status(false, "STOCKFISH NNUE NETWORK MISSING");
            return;
        }
        const std::uintmax_t network_size =
            std::filesystem::file_size(network_file, file_error);
        if (file_error || network_size != UINT64_C(98511183)) {
            report_status(false, "STOCKFISH NNUE NETWORK INVALID");
            return;
        }

        std::call_once(stockfish_tables_once, [] {
            Stockfish::Attacks::init();
            Stockfish::Position::init();
        });
        const std::filesystem::path executable = engine_directory / "stockfish";
        Stockfish::Engine engine{std::optional<std::filesystem::path>(executable)};
        Stockfish::Tune::init(engine.get_options());
        set_engine_option(engine, "Threads", "1");
        set_engine_option(engine, "Hash", "32");

        {
            std::lock_guard<std::mutex> lock(engine_mutex);
            engine_ready = true;
        }
        report_status(true, "STOCKFISH READY");

        for (;;) {
            SearchRequest request;
            {
                std::unique_lock<std::mutex> lock(engine_mutex);
                engine_condition.wait(lock, [] {
                    return stop_requested || pending_request.has_value();
                });
                if (stop_requested) {
                    break;
                }
                request = std::move(*pending_request);
                pending_request.reset();
            }

            const int elo = std::clamp(request.elo,
                Stockfish::Search::Skill::LowestElo,
                Stockfish::Search::Skill::HighestElo);
            set_engine_option(engine, "UCI_LimitStrength", "true");
            set_engine_option(engine, "UCI_Elo", std::to_string(elo));
            if (engine.set_position(request.fen, {}).has_value()) {
                knightforge_on_stockfish_move(request.request_id, "");
                continue;
            }

            std::string best_move;
            engine.set_on_bestmove(
                [&best_move](std::string_view move, std::string_view) {
                    best_move.assign(move.data(), move.size());
                });
            Stockfish::Search::LimitsType limits;
            limits.movetime = 1100;
            engine.go(limits);
            engine.wait_for_search_finished();
            knightforge_on_stockfish_move(request.request_id, best_move.c_str());
        }
    } catch (const std::exception &) {
        {
            std::lock_guard<std::mutex> lock(engine_mutex);
            engine_ready = false;
        }
        report_status(false, "STOCKFISH ENGINE FAILED");
    }
}

}  // namespace

extern "C" bool kf_stockfish_initialize(const char *directory) {
    if (directory == nullptr || *directory == '\0') {
        return false;
    }
    std::lock_guard<std::mutex> lock(engine_mutex);
    if (initialization_started) {
        return true;
    }
    initialization_started = true;
    stop_requested = false;
    engine_directory = std::filesystem::path(directory);
    try {
        engine_thread = std::thread(run_engine_worker);
    } catch (const std::exception &) {
        initialization_started = false;
        report_status(false, "STOCKFISH THREAD FAILED");
        return false;
    }
    return true;
}

extern "C" bool kf_stockfish_request_move(const char *fen, int elo,
                                               std::uint64_t request_id) {
    if (fen == nullptr || *fen == '\0') {
        return false;
    }
    std::lock_guard<std::mutex> lock(engine_mutex);
    if (!initialization_started || stop_requested) {
        return false;
    }
    pending_request = SearchRequest{fen, elo, request_id};
    engine_condition.notify_one();
    return true;
}

extern "C" void kf_stockfish_shutdown(void) {
    {
        std::lock_guard<std::mutex> lock(engine_mutex);
        if (!initialization_started) {
            return;
        }
        stop_requested = true;
        engine_condition.notify_all();
    }
    if (engine_thread.joinable()) {
        engine_thread.join();
    }
    std::lock_guard<std::mutex> lock(engine_mutex);
    pending_request.reset();
    engine_ready = false;
    initialization_started = false;
    stop_requested = false;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_ultrahacker_kightforge_StockfishBridge_nativeInitialize(
    JNIEnv *environment, jclass, jstring directory) {
    if (environment == nullptr || directory == nullptr) {
        return JNI_FALSE;
    }
    const char *path = environment->GetStringUTFChars(directory, nullptr);
    if (path == nullptr) {
        return JNI_FALSE;
    }
    const bool started = kf_stockfish_initialize(path);
    environment->ReleaseStringUTFChars(directory, path);
    return started ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_ultrahacker_kightforge_StockfishBridge_nativeShutdown(JNIEnv *, jclass) {
    kf_stockfish_shutdown();
}
