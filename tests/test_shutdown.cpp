#include "includes.h"
#include "test_sink.h"

#include <chrono>
#include <csignal>
#include <string>
#include <thread>

static_assert(noexcept(spdlog::request_shutdown(1)), "request_shutdown must be noexcept");
static_assert(noexcept(spdlog::shutdown_requested()), "shutdown_requested must be noexcept");
static_assert(noexcept(spdlog::shutdown_request_number()),
              "shutdown_request_number must be noexcept");

TEST_CASE("shutdown flushes file sinks the caller still holds", "[shutdown]") {
    prepare_logdir();
    spdlog::shutdown();
    spdlog::init_thread_pool(256, 4);

    const char *async_name = "test_logs/shutdown_async.log";
    const char *sync_name = "test_logs/shutdown_sync.log";
    std::remove(async_name);
    std::remove(sync_name);

    auto async_logger = spdlog::create_async<spdlog::sinks::basic_file_sink_mt>(
        "shutdown_async", async_name, true, spdlog::file_event_handlers{},
        static_cast<size_t>(64 * 1024));
    auto sync_logger =
        spdlog::basic_logger_mt("shutdown_sync", sync_name, true, spdlog::file_event_handlers{},
                                static_cast<size_t>(64 * 1024));

    for (int i = 0; i < 100; ++i) {
        async_logger->info("async-marker {}", i);
        sync_logger->info("sync-marker {}", i);
    }

    // Fully buffered files: the lines are not on disk yet. If they already
    // are, this test would not be checking the shutdown flush.
    REQUIRE(file_contents(async_name).find("async-marker 0") == std::string::npos);
    REQUIRE(file_contents(sync_name).find("sync-marker 0") == std::string::npos);

    spdlog::shutdown();

    auto async_text = file_contents(async_name);
    auto sync_text = file_contents(sync_name);
    REQUIRE(async_text.find("async-marker 0") != std::string::npos);
    REQUIRE(async_text.find("async-marker 99") != std::string::npos);
    REQUIRE(sync_text.find("sync-marker 0") != std::string::npos);
    REQUIRE(sync_text.find("sync-marker 99") != std::string::npos);
    // Still held, so the bytes came from fflush inside shutdown, not fclose.
    REQUIRE(async_logger);
    REQUIRE(sync_logger);
}

TEST_CASE("shutdown flushes a registered async sink", "[shutdown]") {
    spdlog::shutdown();
    auto logger = spdlog::create_async<spdlog::sinks::test_sink_mt>("shutdown_sink");
    auto sink = std::static_pointer_cast<spdlog::sinks::test_sink_mt>(logger->sinks()[0]);
    logger->info("one");
    logger->info("two");
    spdlog::shutdown();
    REQUIRE(sink->msg_counter() == 2);
    REQUIRE(sink->flush_counter() == 1);

    auto logger2 = spdlog::create_async<spdlog::sinks::test_sink_mt>("shutdown_sink_2");
    auto sink2 = std::static_pointer_cast<spdlog::sinks::test_sink_mt>(logger2->sinks()[0]);
    logger2->info("again");
    spdlog::shutdown();
    REQUIRE(sink2->msg_counter() == 1);
    REQUIRE(sink2->flush_counter() == 1);
}

TEST_CASE("request_shutdown flag and wait", "[shutdown]") {
    spdlog::shutdown();
    REQUIRE_FALSE(spdlog::shutdown_requested());
    REQUIRE(spdlog::shutdown_request_number() == -1);
    REQUIRE_FALSE(spdlog::wait_for_shutdown_request_for(std::chrono::milliseconds(0)));
    REQUIRE_FALSE(spdlog::wait_for_shutdown_request_for(std::chrono::milliseconds(20)));

    spdlog::request_shutdown(-4);
    REQUIRE(spdlog::shutdown_requested());
    REQUIRE(spdlog::shutdown_request_number() == 0);
    REQUIRE(spdlog::wait_for_shutdown_request_for(std::chrono::milliseconds(0)));

    // Request alone does not drop loggers.
    auto logger = spdlog::create<spdlog::sinks::null_sink_mt>("still_registered");
    REQUIRE(spdlog::get("still_registered"));
    spdlog::shutdown();
    REQUIRE_FALSE(spdlog::get("still_registered"));
    REQUIRE_FALSE(spdlog::shutdown_requested());
    REQUIRE(spdlog::shutdown_request_number() == -1);
}

TEST_CASE("wait_for_shutdown_request wakes from another thread", "[shutdown]") {
    spdlog::shutdown();
    std::thread requester([] {
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        spdlog::request_shutdown(15);
    });
    REQUIRE(spdlog::wait_for_shutdown_request_for(std::chrono::seconds(2)));
    REQUIRE(spdlog::shutdown_request_number() == 15);
    requester.join();
    spdlog::shutdown();
    REQUIRE_FALSE(spdlog::shutdown_requested());
}

#if defined(SIGUSR1)
TEST_CASE("request_shutdown from a signal handler", "[shutdown]") {
    prepare_logdir();
    spdlog::shutdown();

    auto logger = spdlog::create_async<spdlog::sinks::basic_file_sink_mt>(
        "sig_logger", "test_logs/signal_shutdown.log", true, spdlog::file_event_handlers{},
        static_cast<size_t>(64 * 1024));
    logger->info("signal-marker");
    REQUIRE(file_contents("test_logs/signal_shutdown.log").find("signal-marker") ==
            std::string::npos);

    struct handler_guard {
        using handler_t = void (*)(int);
        handler_t previous;
        explicit handler_guard(handler_t handler)
            : previous(std::signal(SIGUSR1, handler)) {}
        ~handler_guard() { std::signal(SIGUSR1, previous); }
    } guard([](int sig) { spdlog::request_shutdown(sig); });

    REQUIRE(std::raise(SIGUSR1) == 0);
    REQUIRE(spdlog::shutdown_requested());
    REQUIRE(spdlog::shutdown_request_number() == SIGUSR1);
    REQUIRE(spdlog::get("sig_logger"));

    spdlog::shutdown();
    REQUIRE_FALSE(spdlog::shutdown_requested());
    REQUIRE(file_contents("test_logs/signal_shutdown.log").find("signal-marker") !=
            std::string::npos);
    REQUIRE(logger);
}
#endif
