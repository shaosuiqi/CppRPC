#include "zookeeperutil.h"
#include "Krpcapplication.h"
#include "KrpcLogger.h"

#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace {
using namespace std::chrono_literals;

int get_data(zhandle_t* handle, const char* path, std::string& value)
{
    char buffer[128];
    int length = sizeof(buffer);
    Stat stat{};
    const int result = zoo_get(handle, path, 0, buffer, &length, &stat);
    // zoo_get may truncate to the caller's buffer and still report ZOK.
    if (result == ZOK && length >= 0 && length <= static_cast<int>(sizeof(buffer)) &&
        stat.dataLength == length)
        value.assign(buffer, static_cast<std::size_t>(length));
    else if (result == ZOK)
        return ZBADARGUMENTS;
    return result;
}
}  // namespace

ZkClient::ZkClient() = default;

ZkClient::~ZkClient()
{
    Stop();
}

void ZkClient::Start()
{
    std::unique_lock lock(m_session_mutex);
    if (!m_session_thread.joinable())
    {
        std::string host = KrpcApplication::GetConfig().Load("zookeeperip");
        std::string port = KrpcApplication::GetConfig().Load("zookeeperport");
        if (host.empty() || port.empty())
            throw std::invalid_argument("ZooKeeper address is missing");
        m_hosts = host + ":" + port;
        m_stopping = false;
        m_session_thread = std::thread(&ZkClient::RunSession, this);
    }
    if (!m_session_cv.wait_for(lock, 8s, [this] {
            return m_ready || m_state == ZOO_AUTH_FAILED_STATE || m_stopping;
        }) || !m_ready)
        throw std::runtime_error("ZooKeeper session could not be established");
}

void ZkClient::Stop()
{
    {
        const std::lock_guard lock(m_session_mutex);
        m_stopping = true;
        m_ready = false;
    }
    m_session_cv.notify_all();
    if (m_session_thread.joinable())
        m_session_thread.join();
}

void ZkClient::SessionWatcher(zhandle_t*, int type, int state, const char*, void* context)
{
    if (type != ZOO_SESSION_EVENT)
        return;
    auto& client = *static_cast<ZkClient*>(context);
    {
        const std::lock_guard lock(client.m_session_mutex);
        client.m_state = state;
        ++client.m_session_events;
        client.m_replace |= state == ZOO_EXPIRED_SESSION_STATE;
        if (state != ZOO_CONNECTED_STATE)
        {
            client.m_ready = false;
            client.m_published_revision = 0;
        }
        client.m_dirty = true;
    }
    client.m_session_cv.notify_all();
}

bool ZkClient::Publish(zhandle_t* handle, const Registration& entry)
{
    const int result = zoo_create(handle, entry.path.c_str(), entry.data.data(), entry.data.size(),
                                  &ZOO_OPEN_ACL_UNSAFE, entry.mode, nullptr, 0);
    if (result == ZOK)
        return true;
    if (result != ZNODEEXISTS)
        return false;
    if (entry.mode == 0)
        return true;
    // A name left by another live session cannot be claimed by deleting its node.
    Stat stat{};
    const auto* session = zoo_client_id(handle);
    const auto client_id = session ? session->client_id : 0;
    return client_id != 0 && zoo_exists(handle, entry.path.c_str(), 0, &stat) == ZOK &&
           stat.ephemeralOwner == client_id;
}

void ZkClient::RunSession()
{
    for (;;)
    {
        {
            const std::lock_guard lock(m_session_mutex);
            if (m_stopping || m_state == ZOO_AUTH_FAILED_STATE)
                return;
            m_state = 0;
            m_replace = false;
            m_dirty = false;
        }

        auto* handle = zookeeper_init(m_hosts.c_str(), SessionWatcher, 6000, nullptr, this, 0);
        if (handle)
        {
            {
                const std::unique_lock lock(m_handle_mutex);
                m_zhandle = handle;
            }
            CheckSession(handle);
            {
                const std::unique_lock lock(m_handle_mutex);
                m_zhandle = nullptr;
            }
            zookeeper_close(handle);
        }
        std::unique_lock lock(m_session_mutex);
        m_ready = false;
        if (m_session_cv.wait_for(lock, 250ms, [this] {
                return m_stopping || m_state == ZOO_AUTH_FAILED_STATE;
            }))
            return;
    }
}

void ZkClient::CheckSession(zhandle_t* handle)
{
    bool retry = false;
    std::uint64_t notified_event = 0;
    for (;;)
    {
        std::vector<Registration> registrations;
        std::vector<SessionListener> listeners;
        int state;
        std::uint64_t revision = 0;
        std::uint64_t event = 0;
        {
            std::unique_lock lock(m_session_mutex);
            const auto wake = [this] { return m_dirty || m_stopping; };
            if (retry)
                m_session_cv.wait_for(lock, 300ms, wake);
            else
                m_session_cv.wait(lock, wake);
            if (m_stopping || m_replace || m_state == ZOO_AUTH_FAILED_STATE)
                return;
            m_dirty = false;
            retry = false;
            state = m_state;
            event = m_session_events;
            m_ready = state == ZOO_CONNECTED_STATE;
            if (m_ready)
            {
                registrations = m_registrations;
                revision = m_registration_revision;
            }
            // A disconnect/connect pair can arrive before this thread wakes.
            // Re-observe CONNECTED even when the final state matches the last one.
            if (event != notified_event)
            {
                notified_event = event;
                listeners = m_listeners;
            }
        }
        m_session_cv.notify_all();

        if (state == ZOO_CONNECTED_STATE)
        {
            for (const auto& entry : registrations)
                if (!Publish(handle, entry))
                    retry = true;
            if (!retry)
            {
                {
                    const std::lock_guard lock(m_session_mutex);
                    if (m_ready && !m_replace && event == m_session_events)
                        m_published_revision = revision;
                }
                m_session_cv.notify_all();
            }
        }
        for (const auto& listener : listeners)
            if (listener)
                listener(state);
    }
}

void ZkClient::Create(const char* path, const char* data, int datalen, int state)
{
    if (!path || datalen < 0 || (!data && datalen != 0))
        throw std::invalid_argument("invalid ZooKeeper registration");
    Registration entry{path, data ? std::string(data, datalen) : std::string(), state};
    {
        const std::lock_guard lock(m_session_mutex);
        auto old = std::find_if(m_registrations.begin(), m_registrations.end(),
                                [&](const auto& record) { return record.path == entry.path; });
        if (old == m_registrations.end())
            m_registrations.push_back(std::move(entry));
        else
            *old = std::move(entry);
        ++m_registration_revision;
        m_dirty = true;
    }
    m_session_cv.notify_all();
}

void ZkClient::WaitForRegistrations()
{
    std::unique_lock lock(m_session_mutex);
    const auto revision = m_registration_revision;
    const auto published = [this, revision] { return m_ready && m_published_revision >= revision; };
    if (!m_session_cv.wait_for(lock, 8s, [&] {
            return published() || m_stopping || m_state == ZOO_AUTH_FAILED_STATE;
        }) || !published())
        throw std::runtime_error("ZooKeeper did not acknowledge service registrations");
}

std::string ZkClient::GetData(const char* path)
{
    const std::shared_lock lock(m_handle_mutex);
    std::string data;
    if (m_zhandle)
        get_data(m_zhandle, path, data);
    return data;
}

bool ZkClient::GetChildren(const char* path, watcher_fn fn, void* context, std::vector<std::string>* out)
{
    const std::shared_lock lock(m_handle_mutex);
    if (!out || !path || !m_zhandle)
        return false;

    String_vector children{};
    int status = zoo_wget_children(m_zhandle, path, fn, context, &children);
    if (status == ZNONODE)
    {
        const int exists = zoo_wexists(m_zhandle, path, fn, context, nullptr);
        if (exists == ZNONODE)
        {
            out->clear();
            return true;
        }
        if (exists != ZOK)
            return false;
        status = zoo_wget_children(m_zhandle, path, fn, context, &children);
    }
    if (status != ZOK)
        return false;

    struct ChildrenGuard
    {
        String_vector& children;
        ~ChildrenGuard() { deallocate_String_vector(&children); }
    } guard{children};
    std::vector<std::string> result_nodes;
    for (int i = 0; i < children.count; ++i)
    {
        const auto child = std::string(path) + "/" + children.data[i];
        std::string data;
        const int result = get_data(m_zhandle, child.c_str(), data);
        if (result == ZOK && !data.empty())
            result_nodes.push_back(std::move(data));
        else if (result != ZOK && result != ZNONODE)
            return false;
    }
    *out = std::move(result_nodes);
    return true;
}

void ZkClient::RegisterSessionListener(SessionListener listener)
{
    const std::lock_guard lock(m_session_mutex);
    m_listeners.push_back(std::move(listener));
}
