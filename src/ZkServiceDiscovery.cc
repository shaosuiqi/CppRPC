#include "ZkServiceDiscovery.h"
#include "KrpcLogger.h"

#include <algorithm>
#include <chrono>
#include <utility>

ZkServiceDiscovery::ZkServiceDiscovery(Update update) : m_update(std::move(update)) {}

ZkServiceDiscovery::~ZkServiceDiscovery()
{
    {
        const std::lock_guard lock(m_updater_mtx);
        m_stop = true;
        m_pending_refresh.clear();
    }
    m_updater_cv.notify_all();
    if (m_updater_thread.joinable())
        m_updater_thread.join();
    // Close C-client callbacks while their context is still alive.
    m_zkClient.Stop();
}

void ZkServiceDiscovery::Init()
{
    const std::lock_guard lock(m_init_mutex);
    if (m_updater_thread.joinable())
        return;
    if (!m_listener_registered)
    {
        m_zkClient.RegisterSessionListener([this](int state) {
            if (state == ZOO_CONNECTED_STATE)
                enqueue_refresh({});
        });
        m_listener_registered = true;
    }
    m_zkClient.Start();
    m_updater_thread = std::thread(&ZkServiceDiscovery::updater_loop, this);
}

std::optional<ZkServiceDiscovery::Nodes> ZkServiceDiscovery::GetNodes(const std::string& service_name)
{
    const auto cached = [this, &service_name]() -> std::optional<Nodes> {
        const std::lock_guard lock(m_nodes_mutex);
        const auto found = m_nodes.find(service_name);
        if (found == m_nodes.end())
            return std::nullopt;
        return found->second;
    };
    if (auto nodes = cached())
        return nodes;
    const std::lock_guard lock(m_refresh_serial);
    if (auto nodes = cached())
        return nodes;
    if (!fetch(service_name))
        return std::nullopt;
    return cached();
}

bool ZkServiceDiscovery::fetch(const std::string& service_name)
{
    Nodes nodes;
    const auto path = "/" + service_name;
    if (!m_zkClient.GetChildren(path.c_str(), WatcherCallback, this, &nodes))
        return false;
    std::sort(nodes.begin(), nodes.end());
    nodes.erase(std::unique(nodes.begin(), nodes.end()), nodes.end());

    // Called with m_refresh_serial held. Publish only complete results.
    if (m_update)
        m_update(service_name, nodes);
    const std::lock_guard lock(m_nodes_mutex);
    m_nodes.insert_or_assign(service_name, std::move(nodes));
    return true;
}

void ZkServiceDiscovery::WatcherCallback(zhandle_t*, int type, int, const char* path, void* context)
{
    if (path && (type == ZOO_CHILD_EVENT || type == ZOO_CREATED_EVENT || type == ZOO_DELETED_EVENT))
        static_cast<ZkServiceDiscovery*>(context)->enqueue_refresh(path);
}

void ZkServiceDiscovery::enqueue_refresh(const std::string& path)
{
    {
        const std::lock_guard lock(m_updater_mtx);
        if (m_stop || std::find(m_pending_refresh.begin(), m_pending_refresh.end(), path) != m_pending_refresh.end())
            return;
        m_pending_refresh.push_back(path);
    }
    m_updater_cv.notify_one();
}

void ZkServiceDiscovery::updater_loop()
{
    using namespace std::chrono_literals;
    for (;;)
    {
        std::string path;
        {
            std::unique_lock lock(m_updater_mtx);
            m_updater_cv.wait(lock, [this] { return m_stop || !m_pending_refresh.empty(); });
            if (m_stop)
                return;
            path = std::move(m_pending_refresh.front());
            m_pending_refresh.pop_front();
        }
        if (path.empty())
        {
            refresh_all_watches();
        }
        else if (!refresh_service(path))
        {
            // A one-shot event may already have been consumed. Retry even
            // when the session stays connected and no new event arrives.
            std::unique_lock lock(m_updater_mtx);
            if (m_updater_cv.wait_for(lock, 300ms, [this] { return m_stop; }))
                return;
            lock.unlock();
            enqueue_refresh(path);
        }
    }
}

bool ZkServiceDiscovery::refresh_service(const std::string& path)
{
    const std::lock_guard lock(m_refresh_serial);
    const auto service_name = path.substr(1);
    {
        const std::lock_guard nodes_lock(m_nodes_mutex);
        if (!m_nodes.contains(service_name))
            return true;
    }
    if (fetch(service_name))
        return true;
    LOG(WARNING) << "ServiceDiscovery: refresh failed, keeping prior nodes for " << service_name;
    return false;
}

void ZkServiceDiscovery::refresh_all_watches()
{
    std::vector<std::string> names;
    {
        // Include a first subscription that began just before reconnect.
        const std::lock_guard serial(m_refresh_serial);
        const std::lock_guard lock(m_nodes_mutex);
        for (const auto& [name, _] : m_nodes)
            names.push_back(name);
    }
    for (const auto& name : names)
        enqueue_refresh("/" + name);
}
