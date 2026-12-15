#include "Krpccontroller.h"

#include <stdexcept>
#include <utility>

void Krpccontroller::Reset()
{
    m_failed = false;
    m_errText.clear();
    on_completion_ = nullptr;
}

void Krpccontroller::SetFailed(const std::string& reason)
{
    m_failed = true;
    m_errText = reason;
}

void Krpccontroller::NotifyOnCancel(google::protobuf::Closure* callback)
{
    if (!callback || on_completion_)
        throw std::invalid_argument("expected one completion notification per RPC");
    on_completion_ = callback;
}

void Krpccontroller::Finish()
{
    // Protobuf also requires the notification after a non-canceled RPC.
    if (auto* callback = std::exchange(on_completion_, nullptr))
        callback->Run();
}
