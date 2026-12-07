#ifndef KRPC_LOG_H
#define KRPC_LOG_H

#include <glog/logging.h>

#include <cstddef>
#include <mutex>
#include <string>

class KrpcLogger
{
public:
    explicit KrpcLogger(const char* argv0)
    {
        std::lock_guard lock(m_mutex);
        if (m_users == 0)
        {
            m_owns_logging = !google::IsGoogleLoggingInitialized();
            if (m_owns_logging)
            {
                google::InitGoogleLogging(argv0);
                FLAGS_colorlogtostderr = true;
                FLAGS_logtostderr = true;
            }
        }
        ++m_users;
    }

    ~KrpcLogger()
    {
        std::lock_guard lock(m_mutex);
        if (--m_users == 0 && m_owns_logging)
            google::ShutdownGoogleLogging();
    }

    static void Info(const std::string& message) { LOG(INFO) << message; }
    static void Warning(const std::string& message) { LOG(WARNING) << message; }
    static void ERROR(const std::string& message) { LOG(ERROR) << message; }
    static void Fatal(const std::string& message) { LOG(FATAL) << message; }

    KrpcLogger(const KrpcLogger&) = delete;
    KrpcLogger& operator=(const KrpcLogger&) = delete;

private:
    inline static std::mutex m_mutex;
    inline static std::size_t m_users = 0;
    inline static bool m_owns_logging = false;
};

#endif
