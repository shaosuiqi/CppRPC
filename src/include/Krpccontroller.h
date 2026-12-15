#pragma once

#include <google/protobuf/service.h>
#include <string>

class Krpccontroller : public google::protobuf::RpcController
{
public:
    void Reset() override;
    bool Failed() const override { return m_failed; }
    std::string ErrorText() const override { return m_errText; }
    void SetFailed(const std::string& reason) override;

    // The synchronous transport has no cancellation frame.
    void StartCancel() override {}
    bool IsCanceled() const override { return false; }
    void NotifyOnCancel(google::protobuf::Closure* callback) override;

private:
    friend class KrpcProvider;
    void Finish();

    bool m_failed = false;
    std::string m_errText;
    google::protobuf::Closure* on_completion_ = nullptr;
};
