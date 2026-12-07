#ifndef KRPC_APPLICATION_H
#define KRPC_APPLICATION_H

#include "Krpcconfig.h"

#include <mutex>

class KrpcApplication
{
public:
    // Initialize the configuration before starting worker threads.
    static void Init(int argc, char** argv);
    static KrpcApplication& GetInstance();
    // Only release the singleton after its users have stopped.
    static void deleteInstance();
    static Krpcconfig& GetConfig();

private:
    static Krpcconfig m_config;
    static KrpcApplication* m_application;
    static std::mutex m_mutex;

    KrpcApplication() = default;
    ~KrpcApplication() = default;
    KrpcApplication(const KrpcApplication&) = delete;
    KrpcApplication(KrpcApplication&&) = delete;
};

#endif
