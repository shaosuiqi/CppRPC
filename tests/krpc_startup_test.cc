#include "KrpcLogger.h"
#include "Krpcapplication.h"

#include <array>
#include <exception>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace {
void check(bool result, const char* message)
{
    if (!result)
        throw std::runtime_error(message);
}

void check_config(int argc, char** argv)
{
    Krpcconfig config;
    config.LoadConfigFile(argv[2]);
    check(config.Load("first") == "one", "Duplicate key did not keep the first definition.");
    check(config.Load("long") == std::string(4096, 'x'), "Configuration line was truncated.");
    check(config.Load("expression") == "left=right", "Value after the first equals was changed.");
    check(config.Load("empty").empty(), "Empty value was changed.");
    check(config.Load("last") == "tail", "Final line without a newline was lost.");

    for (int index = 4; index < argc; ++index)
    {
        bool rejected = false;
        try
        {
            config.LoadConfigFile(argv[index]);
        }
        catch (const std::runtime_error&)
        {
            rejected = true;
        }
        check(rejected, "Invalid file was accepted.");
        check(config.Load("first") == "one", "A rejected reload changed existing data.");
        check(config.Load("partial").empty(), "A rejected reload exposed partial data.");
    }

    config.LoadConfigFile(argv[3]);
    check(config.Load("second") == "two", "Successful reload did not replace the data.");
    check(config.Load("first").empty(), "Successful reload retained a stale value.");
}

void check_application(int argc, char** argv)
{
    KrpcApplication::Init(argc, argv);
    KrpcApplication::Init(argc, argv);
    check(KrpcApplication::GetConfig().Load("rpcserverip") == "127.0.0.1",
          "Initialization did not load configuration.");

    std::array<KrpcApplication*, 4> instances{};
    std::array<std::jthread, instances.size()> workers;
    for (std::size_t index = 0; index < workers.size(); ++index)
        workers[index] = std::jthread([&, index] { instances[index] = &KrpcApplication::GetInstance(); });
    for (auto& worker : workers)
        worker.join();
    for (const auto* instance : instances)
        check(instance == instances.front(), "Concurrent callers did not get the same singleton.");

    KrpcApplication::deleteInstance();
    KrpcApplication::deleteInstance();
    (void)KrpcApplication::GetInstance();
}

void check_logging(const char* argv0)
{
    check(!google::IsGoogleLoggingInitialized(), "Test process already owns global logging.");
    std::optional<KrpcLogger> first(std::in_place, argv0);
    std::optional<KrpcLogger> second(std::in_place, argv0);
    check(google::IsGoogleLoggingInitialized(), "KrpcLogger did not initialize glog.");
    first.reset();
    check(google::IsGoogleLoggingInitialized(), "An active logger lost global logging.");
    KrpcLogger::Info("krpc startup logger remains active");
    second.reset();
    check(!google::IsGoogleLoggingInitialized(), "The last Krpc logger did not release glog.");

    google::InitGoogleLogging(argv0);
    {
        KrpcLogger borrowed(argv0);
    }
    check(google::IsGoogleLoggingInitialized(), "KrpcLogger shut down external logging.");
    google::ShutdownGoogleLogging();
}
}  // namespace

int main(int argc, char** argv)
{
    try
    {
        const std::string_view mode = argc > 1 ? argv[1] : "";
        if (mode == "config" && argc >= 5)
            check_config(argc, argv);
        else if (mode == "application")
            check_application(argc - 1, argv + 1);
        else if (mode == "logging")
            check_logging(argv[0]);
        else
            throw std::invalid_argument("Unknown startup test mode.");
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
