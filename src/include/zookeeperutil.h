#ifndef KRPC_ZOOKEEPERUTIL_H
#define KRPC_ZOOKEEPERUTIL_H

#include <zookeeper/zookeeper.h>

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

class ZkClient
{
public:
    ZkClient();
    ~ZkClient();
    void Start();
    void Stop();
    void Create(const char* path, const char* data, int datalen, int state = 0);
    void WaitForRegistrations();
    std::string GetData(const char* path);
    bool GetChildren(const char* path, watcher_fn fn, void* cbContext, std::vector<std::string>* out);

    using SessionListener = std::function<void(int state)>;
    void RegisterSessionListener(SessionListener cb);

private:
    struct Registration
    {
        std::string path;
        std::string data;
        int mode;
    };

    static void SessionWatcher(zhandle_t*, int type, int state, const char*, void* context);
    void RunSession();
    void CheckSession(zhandle_t* handle);
    static bool Publish(zhandle_t* handle, const Registration& entry);

    zhandle_t* m_zhandle = nullptr;
    std::shared_mutex m_handle_mutex;

    std::mutex m_session_mutex;
    std::condition_variable m_session_cv;
    std::vector<Registration> m_registrations;
    std::vector<SessionListener> m_listeners;
    std::string m_hosts;
    std::thread m_session_thread;
    std::uint64_t m_session_events = 0;
    std::uint64_t m_registration_revision = 0;
    std::uint64_t m_published_revision = 0;
    int m_state = 0;
    bool m_dirty = false;
    bool m_replace = false;
    bool m_ready = false;
    bool m_stopping = false;
};

#endif
