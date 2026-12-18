// Sequoia 15.8.3 (24H241) ABI views of native-owned objects. Never instantiate
// or derive from these partial declarations.
//
// Verified against IO80211Family from BootKernelExtensions.kc:
//   * IO80211BufferPool::getBuffer is a virtual at vtable +0x118 (the base
//     class slot is a "should not be called" stub; IO80211StaticBufferPool
//     overrides it at the same +0x118, and allocBufferSingle calls it that way).
//   * IO80211Buffer's vtable slots at +0x118..+0x128 are 0 on 15.8.3 (pure),
//     so Tahoe's virtual dispatch for returnBuffer/getCapacity/getBytesNoCopy
//     jumps into garbage. The real implementations are ordinary exported
//     symbols, and Apple's own IO80211StaticBufferPool::returnBuffer calls
//     IO80211Buffer::zero() directly. Declare the buffer methods non-virtual
//     here so the calls become direct symbol references.
#pragma once
#include <libkern/c++/OSObject.h>
class IO80211Buffer : public OSObject {
    IO80211Buffer();
public:
    void returnBuffer();                                 // __ZN13IO80211Buffer12returnBufferEv
    void zero();                                         // __ZN13IO80211Buffer4zeroEv
    void setLength(size_t);                              // __ZN13IO80211Buffer9setLengthEm
    size_t getCapacity() const;                          // __ZNK13IO80211Buffer11getCapacityEv
    void *getBytesNoCopy();                              // __ZN13IO80211Buffer14getBytesNoCopyEv
    void *getBytesNoCopy(size_t, size_t);                // __ZN13IO80211Buffer14getBytesNoCopyEmm
};
class IO80211BufferPool : public OSObject {
    IO80211BufferPool();
public:
    virtual IO80211Buffer *getBuffer();                  // 0x118
};
class IO80211Controller;
class IO80211VirtualInterface;
extern "C" IO80211BufferPool *itlGetMgmtFramePool(IO80211Controller*)
    __asm__("__ZN17IO80211Controller16getMgmtFramePoolEv");
// This overload consumes the pool-buffer lease on every path: it returns the
// buffer itself or transfers it to the peer manager. Do not return it twice.
extern "C" void itlSubmitMgmtFrame(IO80211VirtualInterface*, IO80211Buffer*, unsigned int, void*, unsigned long)
    __asm__("__ZN23IO80211VirtualInterface11bpfTapInputEP13IO80211BufferjPvm");
