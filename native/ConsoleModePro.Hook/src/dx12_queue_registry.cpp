#include "consolemode/dx12_queue_registry.h"

namespace consolemode {

void Dx12QueueRegistry::RegisterAuthoritativeSwapChainQueue(
    uintptr_t swap_chain,
    uintptr_t device,
    uintptr_t queue) {
    if (device == 0 || queue == 0) {
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (swap_chain != 0) {
        swapchain_queues_[swap_chain] = queue;
    }
    authoritative_device_queues_[device] = queue;
}

void Dx12QueueRegistry::ObserveExecuteCommandLists(
    uintptr_t device,
    uintptr_t queue,
    uint32_t thread_id) {
    if (device == 0 || queue == 0) {
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    thread_fallback_queues_[DeviceThreadKey{ device, thread_id }] = queue;
    device_fallback_queues_[device] = queue;
}

uintptr_t Dx12QueueRegistry::ResolveQueue(
    uintptr_t swap_chain,
    uintptr_t device,
    uint32_t present_thread_id) const {
    std::lock_guard<std::mutex> lock(mutex_);

    if (swap_chain != 0) {
        auto sc_it = swapchain_queues_.find(swap_chain);
        if (sc_it != swapchain_queues_.end()) {
            return sc_it->second;
        }
    }

    if (device != 0) {
        auto auth_dev_it = authoritative_device_queues_.find(device);
        if (auth_dev_it != authoritative_device_queues_.end()) {
            return auth_dev_it->second;
        }

        auto thread_it = thread_fallback_queues_.find(DeviceThreadKey{ device, present_thread_id });
        if (thread_it != thread_fallback_queues_.end()) {
            return thread_it->second;
        }

        auto dev_it = device_fallback_queues_.find(device);
        if (dev_it != device_fallback_queues_.end()) {
            return dev_it->second;
        }
    }

    return 0;
}

bool Dx12QueueRegistry::HasAuthoritativeQueue(uintptr_t swap_chain, uintptr_t device) const {
    std::lock_guard<std::mutex> lock(mutex_);

    if (swap_chain != 0 && swapchain_queues_.find(swap_chain) != swapchain_queues_.end()) {
        return true;
    }
    if (device != 0 && authoritative_device_queues_.find(device) != authoritative_device_queues_.end()) {
        return true;
    }
    return false;
}

void Dx12QueueRegistry::UnregisterSwapChain(uintptr_t swap_chain) {
    if (swap_chain == 0) {
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    swapchain_queues_.erase(swap_chain);
}

void Dx12QueueRegistry::Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    swapchain_queues_.clear();
    authoritative_device_queues_.clear();
    thread_fallback_queues_.clear();
    device_fallback_queues_.clear();
}

Dx12QueueRegistry& GlobalDx12QueueRegistry() {
    static Dx12QueueRegistry instance;
    return instance;
}

} // namespace consolemode
