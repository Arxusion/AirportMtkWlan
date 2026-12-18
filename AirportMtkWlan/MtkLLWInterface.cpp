#if defined(MTK_NATIVE_AWDL) && defined(AIRPORT_WCL)
// Companion ABI and two-queue registration adapted from minhnhan-tran/AirportItlwm
// bd8061d (GPL-2.0), AirportItlwmAWDLInterface.cpp. MTK owns the radio and gate.
#include "AirportItlwmV2.hpp"
#include "MtkAwdlInterface.hpp"
#include "MtkLLWInterface.hpp"
#include <Airport/AWDLCompat.h>

OSDefineMetaClassAndStructors(MtkLLWInterface, IO80211InfraInterface)

SInt32 MtkLLWInterface::initBSDInterfaceParameters(ifnet_init_eparams *params, sockaddr_dl **addr)
{
    auto result = IO80211InfraInterface::initBSDInterfaceParameters(params, addr);
    if (!result && params) {
        // LLW shares the AWDL MAC, so ifnet needs a separate key for this interface.
        uniqueId = reinterpret_cast<uintptr_t>(this);
        auto *raw = reinterpret_cast<uint8_t *>(params);
        const void *key = &uniqueId;
        const uint32_t size = sizeof(uniqueId);
        memcpy(raw + 0x10, &key, sizeof(key));
        memcpy(raw + 0x18, &size, sizeof(size));
    }
    return result;
}

bool MtkLLWInterface::setup(IOWorkLoop *wl, const ether_addr &mac)
{
    loop = wl;
    loop->retain();
    IOSkywalkPacketBufferPool::PoolOptions opts = {1024, 1024, 2048, 1, 4096, 0, 0};
    // Sequoia refuses quantum-pool metadata for a network interface; use a
    // packet pool (type 1) so llw0 attaches, matching the AWDL interface.
#if __IO80211_TARGET == __MAC_15_2
    const UInt32 poolType = 1;
#else
    const UInt32 poolType = 0;
#endif
    pool = IOSkywalkPacketBufferPool::withName("MtkLLWPool", this, poolType, &opts);
    if (!pool) return false;
    queues[0] = itlMakeTxSubmission(pool, 64, 0, this, submit, this, 0);
    queues[1] = itlMakeRxCompletion(pool, 128, 0, this,
        [](OSObject *, IOSkywalkRxCompletionQueue *, IOSkywalkPacket **, UInt32, void *) -> UInt32 {
            return 0;
        }, this, 0);
    for (auto *q : queues) {
        if (!q || loop->addEventSource(q) != kIOReturnSuccess) return false;
        ++added;
        q->disable();
    }
    RegistrationInfo info = {};
    if (!initRegistrationInfo(&info, 1, sizeof(info))) return false;
    auto put = [&](unsigned off, UInt32 v) { memcpy(info.bytes + off, &v, sizeof(v)); };
    put(0x0c, 3);
    put(0x14, 2);
    put(0x24, 0x80);
    put(0x28, 0x80);
    const char *prefix = "llw";
    memcpy(info.bytes + 0x30, &prefix, sizeof(prefix));
    put(0x38, 0);
    UInt16 headroom = 64;
    memcpy(info.bytes + 0x3c, &headroom, sizeof(headroom));
    put(0x40, 4);
    memcpy(info.bytes + 0x108, &mac, sizeof(mac));
    IOSkywalkPacketQueue *pair[] = {reinterpret_cast<IOSkywalkPacketQueue *>(queues[0]),
                                   reinterpret_cast<IOSkywalkPacketQueue *>(queues[1])};
    registered = registerInfraEthernetInterface(&info, pair, 2, pool, pool) == kIOReturnSuccess;
    return registered;
}

void MtkLLWInterface::stop(IOService *provider)
{
    while (added) {
        auto *q = queues[--added];
        q->disable();
        loop->removeEventSource(q);
    }
    if (registered) deregisterEthernetInterface(0);
    registered = false;
    for (auto &q : queues) OSSafeReleaseNULL(q);
    OSSafeReleaseNULL(pool);
    OSSafeReleaseNULL(loop);
    IO80211InfraInterface::stop(provider);
}

void MtkLLWInterface::count(uint32_t &counter, const char *key)
{
    if (++counter <= 8 || !(counter % 128)) setProperty(key, counter, 32);
}

UInt32 MtkLLWInterface::submit(OSObject *owner, IOSkywalkTxSubmissionQueue *,
                               IOSkywalkPacket *const *packets, UInt32 n, void *)
{
    auto *self = static_cast<MtkLLWInterface *>(owner);
    if (!packets || !self->loop || !self->loop->inGate()) return 0;
    auto *a = self->parent;
    auto *pool = reinterpret_cast<ItlSkywalkPoolView *>(self->pool);
    for (unsigned i = 0; i < n; ++i) {
        auto *p = reinterpret_cast<ItlSkywalkPacketView *>(packets[i]);
        if (!p) continue;
        const unsigned len = p->getDataLength(), off = itlPacketGetDataOffset(p);
        auto *base = p->getPacketBufferCount() == 1 ?
            reinterpret_cast<const uint8_t *>(p->getDataVirtualAddress()) : nullptr;
        // Limit LLW occupancy in the shared queue and reject traffic for a different session owner.
        if (self->rejects.accept(a!=nullptr, a && a->ipv6Enabled, a && a->dataFrames,
            a && a->llwQueued<32, a && a->dataQueued<a->dataCapacity-a->dataDoneCapacity,
            base,off,len,[a](const uint8_t *dst) {
                return !a->currentSessionPlan.hasOwner || a->currentSessionPlan.matchesOwner(dst);
            })) {
            auto &slot = a->dataFrames[(a->dataHead + a->dataQueued++) % a->dataCapacity];
            slot.queuedUS = a->clockUS();
            slot.lowLatency = true;
            ++a->llwQueued;
            slot.heldForChannel = 0;
            slot.length = len;
            memcpy(slot.bytes, base + off, len);
            // Normalize before scheduling so the queue and radio see the same source.
            const auto mac = __atomic_load_n(&a->requestedMac, __ATOMIC_RELAXED);
            memcpy(slot.bytes + 6, &mac, 6);
            self->count(self->tx, "MtkLLWTxQueued");
        } else {
            ++self->txDrop;
            self->count(self->dropped, "MtkLLWDrops");
        }
        // This two-queue nexus has no separate TX completion queue.
        pool->deallocatePacket(p);
    }
    if (a && a->dataQueued) a->scheduleDataPump();
    return n;
}

void MtkLLWInterface::receive(const ItlAWDL::DataFrameView &view)
{
    if (!parent || !loop || !loop->inGate() || !registered) return;
    auto *buffers = reinterpret_cast<ItlSkywalkPoolView *>(pool);
    ItlSkywalkPacketView *p = nullptr;
    // RX uses only a completion queue. Return the packet to the pool if enqueue fails.
    if (buffers->allocatePacket(1, &p, 1) != kIOReturnSuccess || !p) {
        ++rxDrop;
        count(dropped, "MtkLLWDrops");
        return;
    }
    if (p->prepareWithQueue(nullptr, 2, 0) == kIOReturnSuccess &&
        p->getPacketBufferCount() == 1 && itlPacketSetHeadroom(p, 0) == kIOReturnSuccess &&
        itlPacketSetLinkHeaderLength(p, 14) == kIOReturnSuccess &&
        p->setDataLength(view.ip.length + 14) == kIOReturnSuccess) {
        auto *base = reinterpret_cast<uint8_t *>(p->getDataVirtualAddress());
        unsigned off = itlPacketGetDataOffset(p);
        size_t written = 0;
        if (base && off < 2048 && ItlAWDL::copyDataEthernet(view, base + off, 2048 - off,
                &written) == ItlAWDL::BuildResult::Ready &&
            written == view.ip.length + 14) {
            if (itlRxEnqueue(queues[1], &p, 1, 0) == kIOReturnSuccess) {
                count(rx, "MtkLLWRxDelivered");
                return;
            }
        }
    }
    buffers->deallocatePacket(p);
    ++rxDrop;
    count(dropped, "MtkLLWDrops");
}

IOReturn MtkAWDLInterface::setCOMPANION_SKYWALK_IF_CREATE(apple80211_companion_skywalk_if_create *data)
{
    if (!llwLock) return record(__FUNCTION__);
    if (!data) return kIOReturnBadArgument;
    // On enable, return the interface name in the caller's request buffer.
    struct Request { uint32_t version, enable; char name[16]; };
    auto *request = reinterpret_cast<Request *>(data);
    if (request->enable > 1) return kIOReturnBadArgument;
    IOLockLock(llwLock);
    if (!llwCall) {
        IOLockUnlock(llwLock);
        return kIOReturnNotReady;
    }
    wantLLW = request->enable != 0;
    if (wantLLW) strlcpy(request->name, "llw0", sizeof(request->name));
    if (llwReady) thread_call_enter(llwCall);
    IOLockUnlock(llwLock);
    return kIOReturnSuccess;
}

// Serialize attach and detach on the worker. Calling start() from the
// companion ioctl could wait for the gate already held by the caller.
void MtkAWDLInterface::llwWorker(void *context, void *)
{
    auto *a = static_cast<MtkAWDLInterface *>(context);
    IOLockLock(a->llwLock);
    const bool create = a->wantLLW && a->llwCall;
    IOLockUnlock(a->llwLock);
    if (!a->workLoop) return;
    if (!create) {
        MtkLLWInterface *old = nullptr;
        a->workLoop->runAction([](OSObject *owner, void *arg, void *, void *, void *) -> IOReturn {
            auto *self = static_cast<MtkAWDLInterface *>(owner);
            auto *child = self->llw;
            if (child) {
                self->llw = nullptr;
                child->parent = nullptr;
                // Remove LLW frames without reordering the remaining AWDL queue.
                unsigned kept = 0;
                for (unsigned i = 0; i < self->dataQueued; ++i) {
                    const auto &slot = self->dataFrames[(self->dataHead + i) % dataCapacity];
                    if (slot.lowLatency) continue;
                    if (i != kept)
                        self->dataFrames[(self->dataHead + kept) % dataCapacity] = slot;
                    ++kept;
                }
                self->dataQueued = kept;
                self->llwAudit.detached += self->llwQueued;
                self->llwQueued = 0;
                self->llwFlows.clear();
                for (auto *q : child->queues) if (q) q->disable();
                *static_cast<MtkLLWInterface **>(arg) = child;
            }
            return kIOReturnSuccess;
        }, a, &old);
        if (old) {
            a->setCompanionLowLatencySkywalkInterface(nullptr);
            old->setParentInterface(nullptr);
            old->terminate();
            old->release();
            a->setProperty("MtkLLWStatus", "detached");
        }
        return;
    }
    auto *controller = a->getProvider();
    if (!controller || a->llw || a->isInactive()) return;
    a->setProperty("MtkLLWStatus", "creating");
    const auto raw = __atomic_load_n(&a->requestedMac, __ATOMIC_RELAXED);
    ether_addr mac = {};
    memcpy(&mac, &raw, sizeof(mac));
    if (!raw || (mac.octet[0] & 1)) {
        a->setProperty("MtkLLWStatus", "invalid AWDL MAC");
        return;
    }
    auto *child = new MtkLLWInterface;
    if (!child || !child->init()) {
        OSSafeReleaseNULL(child);
        a->setProperty("MtkLLWStatus", "init failed");
        return;
    }
    child->setInterfaceRole(2);
    child->setLowLatencyEnabled(true);
    child->setParentInterface(a);
    child->setCompanionInterfaceId(a->getInterfaceId());
    child->setInitMacAddress(mac);
    const bool attached = child->attach(controller);
    const bool started = attached && child->start(controller);
    if (!started || !child->setup(a->workLoop, mac)) {
        a->setProperty("MtkLLWStatus", !attached ? "attach failed" : !started ? "start failed" : "queue setup failed");
        child->setParentInterface(nullptr);
        if (started) child->stop(controller);
        if (attached) child->detach(controller);
        child->release();
        return;
    }
    child->setInterfaceRole(2);
    a->setCompanionLowLatencySkywalkInterface(child);
    a->workLoop->runAction([](OSObject *owner, void *arg, void *, void *, void *) -> IOReturn {
        auto *self = static_cast<MtkAWDLInterface *>(owner);
        self->llw = static_cast<MtkLLWInterface *>(arg);
        self->llw->parent = self;
        for (auto *q : self->llw->queues) q->enable();
        return kIOReturnSuccess;
    }, a, child);
    child->registerService(kIOServiceAsynchronous);
    for (unsigned i = 0; i < 150 && !child->getBSDInterface(); ++i) {
        IOLockLock(a->llwLock);
        bool cancel = !a->llwCall || !a->wantLLW;
        IOLockUnlock(a->llwLock);
        if (cancel) return;
        IOSleep(20);
    }
    if (child->getBSDInterface()) {
        child->reportLinkStatus(3, 0x80);
#if __IO80211_TARGET == __MAC_26_0
        child->setLinkState(kIO80211NetworkLinkUp, 0, false, 0, 0);
#else
        // 24H241 setLinkState(IO80211LinkState, uint, bool, uint) has no
        // trailing options word.
        child->setLinkState(kIO80211NetworkLinkUp, 0, false, 0);
#endif
        a->setProperty("MtkLLWStatus", "link requested");
    } else {
        a->setProperty("MtkLLWStatus", "BSD attach timeout");
    }
}

void MtkAWDLInterface::stopLLW()
{
    if (!llwLock) return;
    IOLockLock(llwLock);
    auto call = llwCall;
    llwCall = nullptr;
    wantLLW = false;
    IOLockUnlock(llwLock);
    if (!call) return;
    thread_call_cancel_wait(call);
    thread_call_free(call);
    llwWorker(this, nullptr);
}
#endif
