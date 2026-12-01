#include <atomic>
#include <memory>

int main()
{
    // Exercise the standard-library specialization used by Krpc's routing snapshots.
    std::atomic<std::shared_ptr<const int>> published;
    const auto snapshot = std::make_shared<const int>(42);
    published.store(snapshot, std::memory_order_release);
    const auto observed = published.load(std::memory_order_acquire);
    return observed == snapshot && *observed == 42 ? 0 : 1;
}
