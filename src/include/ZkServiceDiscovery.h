#pragma once

#include "zookeeperutil.h"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

// Registry and one-shot watches, independent of endpoint selection.
class ZkServiceDiscovery
{
public:
    using Nodes = std::vector<std::string>;
    using Update = std::function<void(const std::string&, const Nodes&)>;

    explicit ZkServiceDiscovery(Update update = {});
    ~ZkServiceDiscovery();
    void Init();
    // Missing service is an empty list. A failed initial fetch has no value.
    std::optional<Nodes> GetNodes(const std::string& service_name);

private:
    static void WatcherCallback(zhandle_t*, int type, int state, const char* path, void* context);
    void enqueue_refresh(const std::string& path);
    void updater_loop();
    void refresh_all_watches();
    bool refresh_service(const std::string& path);
    bool fetch(const std::string& service_name);

    std::mutex m_init_mutex;
    bool m_listener_registered = false;
    ZkClient m_zkClient;
    Update m_update;
    std::mutex m_refresh_serial;
    std::mutex m_nodes_mutex;
    std::unordered_map<std::string, Nodes> m_nodes;
    std::thread m_updater_thread;
    std::mutex m_updater_mtx;
    std::condition_variable m_updater_cv;
    std::deque<std::string> m_pending_refresh;
    bool m_stop = false;
};
