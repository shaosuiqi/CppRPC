#include "Krpcapplication.h"

#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <unistd.h>
#include <utility>

Krpcconfig KrpcApplication::m_config;
std::mutex KrpcApplication::m_mutex;
KrpcApplication* KrpcApplication::m_application = nullptr;

namespace {
[[noreturn]] void usage_error(std::string_view message)
{
    std::cerr << message << "\nUsage: <program> -i <config-file>\n";
    std::exit(EXIT_FAILURE);
}
}  // namespace

void KrpcApplication::Init(int argc, char** argv)
{
    std::string config_file;
    optind = 0;  // GNU getopt: restart option parsing for a new initialization.
    const int old_opterr = opterr;
    opterr = 0;
    for (int option; (option = getopt(argc, argv, ":i:")) != -1;)
    {
        if (option == 'i')
            config_file = optarg;
        else if (option == ':')
            usage_error("Missing value for -i.");
        else
            usage_error("Unknown option.");
    }
    opterr = old_opterr;
    if (optind != argc)
        usage_error("Unexpected positional argument.");
    if (config_file.empty())
        usage_error("A configuration file is required.");

    try
    {
        m_config.LoadConfigFile(config_file.c_str());
    }
    catch (const std::exception& error)
    {
        std::cerr << "Krpc initialization failed: " << error.what() << '\n';
        std::exit(EXIT_FAILURE);
    }
}

KrpcApplication& KrpcApplication::GetInstance()
{
    std::lock_guard lock(m_mutex);
    if (m_application == nullptr)
    {
        static const bool registered = std::atexit(deleteInstance) == 0;
        if (!registered)
            throw std::runtime_error("Cannot register Krpc application cleanup.");
        m_application = new KrpcApplication();
    }
    return *m_application;
}

void KrpcApplication::deleteInstance()
{
    std::lock_guard lock(m_mutex);
    delete std::exchange(m_application, nullptr);
}

Krpcconfig& KrpcApplication::GetConfig()
{
    return m_config;
}
