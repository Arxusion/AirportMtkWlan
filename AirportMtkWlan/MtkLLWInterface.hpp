#pragma once
#if __IO80211_TARGET == __MAC_26_0
#include <Airport/macOS26/IO80211InfraInterface.h>
#else
#include <Airport/macOS15/IO80211InfraInterface.h>
#endif
#include <HAL/MtkAwdlData.hpp>

// The AWDL workloop serializes packet delivery and changes to the LLW binding.
class MtkLLWInterface final : public IO80211InfraInterface {
    OSDeclareDefaultStructors(MtkLLWInterface)
    friend class MtkAWDLInterface;
    MtkAWDLInterface *parent = nullptr;
    IOWorkLoop *loop = nullptr;
    IOSkywalkPacketBufferPool *pool = nullptr;
    IOEventSource *queues[2] = {};
    unsigned added = 0;
    bool registered = false;
    uint64_t uniqueId = 0;
    MtkAwdl::LLWRejects rejects;
    uint32_t tx = 0, rx = 0, dropped = 0, txDrop = 0, rxDrop = 0;
    static UInt32 submit(OSObject *, IOSkywalkTxSubmissionQueue *, IOSkywalkPacket *const *, UInt32, void *);
    bool setup(IOWorkLoop *, const ether_addr &);
    void receive(const ItlAWDL::DataFrameView &);
    void count(uint32_t &, const char *);
public:
    const char *getBSDNamePrefix() override { return "llw"; }
    SInt32 initBSDInterfaceParameters(ifnet_init_eparams *, sockaddr_dl **) override;
#if __IO80211_TARGET == __MAC_26_0
    IOReturn setMacAddress(mloAddrArray &) override { return kIOReturnSuccess; }
#else
    IOReturn setMacAddress(ether_addr &) override { return kIOReturnSuccess; }
#endif
    void stop(IOService *) override;
};
