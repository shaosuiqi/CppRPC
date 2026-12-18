#include "Krpcprovider.h"

#include <cassert>

void KrpcProvider::StartWorkers()
{
    const int workers = ConfigInt("rpcworkers", 100, 256);
    const int limit = ConfigInt("rpcmaxoutstanding", 4096, 65536);
    dispatch_ = &KrpcProvider::DispatchWorker;
    m_queue_limit = limit;
    // Admission counts queued AND running work. A reserved slot always fits.
    m_thread_pool.setMaxQueueSize(limit);
    m_thread_pool.start(workers);
}

void KrpcProvider::RunWithWorkers()
{
    auto server = CreateServer(ListenAddress());
    StartWorkers();
    server->start();
    event_loop.loop();
    m_thread_pool.stop();
}

std::size_t KrpcProvider::OutstandingRequests() const
{
    std::lock_guard lock(m_work_mutex);
    return m_outstanding;
}

bool KrpcProvider::TryStartTask()
{
    std::lock_guard lock(m_work_mutex);
    if (m_stopping || m_outstanding >= m_queue_limit)
        return false;
    ++m_outstanding;
    return true;
}

void KrpcProvider::FinishTask()
{
    std::lock_guard lock(m_work_mutex);
    assert(m_outstanding > 0);
    if (--m_outstanding == 0 && m_stopping)
        event_loop.quit();
}

void KrpcProvider::Quit()
{
    // Muduo's stop() joins workers but can discard queued tasks. Close
    // admission first, leaving the loops alive for accepted completions.
    std::lock_guard lock(m_work_mutex);
    if (m_stopping)
        return;
    m_stopping = true;
    if (m_outstanding == 0)
    {
        // loop() clears a pre-existing quit flag. Queue the request so a
        // stop racing startup is also observed on the first iteration.
        event_loop.queueInLoop([this] { event_loop.quit(); });
        if (event_loop.isInLoopThread())
            event_loop.wakeup();
    }
}

void KrpcProvider::DispatchWorker(const muduo::net::TcpConnectionPtr& conn, Target target,
                                  std::string_view payload)
{
    if (!TryStartTask())
    {
        conn->forceClose();
        return;
    }
    try
    {
        m_thread_pool.run([this, weak = std::weak_ptr(conn), target, payload = std::string(payload)] {
            auto live = weak.lock();
            if (!live)
            {
                FinishTask();
                return;
            }

            thread_local std::string t_send;
            try
            {
                if (!Invoke(target, payload, t_send))
                    t_send.clear();
            }
            catch (...)
            {
                t_send.clear();
            }
            // A valid response always has a length prefix. Empty means close
            // on the owning I/O loop, without reusing a previous response.
            try
            {
                SendRpcResponse(live, t_send);
            }
            catch (...)
            {
                // Copying a large response into the loop's functor can fail.
                live->getLoop()->queueInLoop([this, live] {
                    live->forceClose();
                    FinishTask();
                });
            }
        });
    }
    catch (...)
    {
        FinishTask();
        throw;  // OnMessage closes the connection on submission failure.
    }
}
