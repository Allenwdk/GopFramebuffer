#define NATIVE_GPU_TRACE_OPTIONAL
#include "NativeGpuTrace.h"
#include "NativeLegacyRequest.h"
// SPDX-License-Identifier: BSD-2-Clause-Patent
// Reuse the unchanged original generic framebuffer implementation. Unknown
// backend leaves stop; this class is not yet a published system display.
#include "OriginalLegacyFramebufferABI.h"
#include "NativeExternalDisplay.h"
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
#include <libkern/crypto/sha2.h>
#include <uuid/uuid.h>
extern "C" IOReturn native_legacy_send_notification(uint64_t *, IOReturn, uint64_t *, uint32_t, uint32_t);
extern "C" uint64_t native_legacy_surface_plane_base(OSObject *,uint32_t);
extern "C" uint64_t native_legacy_surface_plane_stride(OSObject *,uint32_t);
extern "C" void FlushPoC_DcacheRegion(vm_offset_t,unsigned);
#endif
#include "NativeGOPWire.h"
#include "NativeHalfCodes.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOTimerEventSource.h>
#include <kern/thread_call.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/clock.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMpowerState.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <pexpert/pexpert.h>
#if defined(NATIVE_LEGACY_SURFACE_ID)
#include <kern/thread.h>
#include <sys/proc.h>
#endif
#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/OSKextLib.h>
#include <kern/thread.h>
#endif
extern "C" __attribute__((noreturn)) void native_legacy_backend_guard(unsigned,void *,void *);
extern "C" IOService *native_legacy_display_allocate(void);
extern "C" bool native_legacy_gop_mapping_observed(IOService *,IOMemoryMap *,uint32_t,uint32_t);
extern "C" void native_legacy_registration_observed(IOService *);
extern "C" void native_legacy_swap_stage(unsigned);
extern "C" void native_legacy_client_enter(task_t,uint32_t);
extern "C" void native_legacy_client_observed(IOReturn,IOUserClient *);
extern "C" void native_legacy_pm_observed(unsigned,IOReturn,unsigned long);
extern "C" IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *);
extern "C" uint64_t native_legacy_surface_width(OSObject *),native_legacy_surface_height(OSObject *);
extern "C" uint64_t native_legacy_surface_stride(OSObject *),native_legacy_surface_allocation(OSObject *);
extern "C" uint32_t native_legacy_surface_format(OSObject *),native_legacy_surface_planes(OSObject *);
#if defined(NATIVE_LEGACY_SURFACE_ID)
extern "C" uint32_t native_legacy_surface_id(OSObject *);
#endif
extern "C" void native_legacy_frame_observed(unsigned kind,uint64_t count,uint64_t minx,uint64_t miny,uint64_t maxx,uint64_t maxy);
extern "C" void native_legacy_frame_colors_observed(const uint32_t *colors,const uint64_t *counts,uint64_t other);
extern "C" void native_legacy_swap_validation_observed(bool,unsigned,const void *,const void *);
// The surface of a rejected swap, as the validator read it: width, height, format, planes, stride, allocation, descriptor length.
extern "C" void native_legacy_surface_rejected(uint64_t,uint64_t,uint32_t,uint32_t,uint64_t,uint64_t,uint64_t);
extern "C" bool native_legacy_prepare_scanout(void);
extern "C" void native_legacy_transfer_observed(IOReturn,const void *,uint64_t);
extern "C" void native_legacy_copy_timing_observed(uint64_t ticks,uint64_t bytes);
extern "C" void native_legacy_retirement_observed(IOService *);
// GPU hand-off (boot-arg fb-gpu=1): the frame is offered to the privileged GPU client instead of being copied; the swap retires when the
// client reports the GPU copy done (native_legacy_gpu_complete). A refused offer or a failed copy uses the CPU copy below and is counted.
// format: NGP_BGRX8888, or for a half-float surface NGP_RGBA16F_LINEAR / NGP_RGBA16F_ENCODED (the client converts it on the GPU).
extern "C" bool native_legacy_gpu_offer(void *display,IOMemoryDescriptor *,uint64_t stride,uint32_t width,uint32_t height,uint32_t format);
// The compositor's swapped surfaces, for a display that fetches them itself: [0] distinct surfaces seen, [1] swaps checked; for the first four, at
// [2 + 3 * k]: allocation bytes, physical segments, largest segment (KiB). The pages are wired for the count and released.
extern "C" {volatile uint32_t native_legacy_surfaces[14];}
// Direct scanout (dpu-scanout=2): the display's two pipes fetch the compositor's surface through the display bank's window
// (NativeUfs native_ufs_dpu_map). [0] flips, [1] surfaces mapped, [2] map failures, [3] latches that took over 50 ms, [4] longest latch (us),
// [5] latch total (us, for the mean), [6] surfaces let go, [7] swaps that fell back to the copy, [8] flips back to the boot memory,
// [9] swaps held back until the GPU had written the frame (the compositor submits the swap when the command buffer is scheduled), [10] total
// and [11] longest wait (us), [12] waits that reached 250 ms, [13] waits of 8 ms or more (longer than a refresh at 120 Hz: the frame missed a flip).
extern "C" {volatile uint32_t native_legacy_direct[14];}
extern "C" bool native_adreno_fences(uint32_t *submitted,uint32_t *retired) __attribute__((weak_import));
extern "C" bool native_adreno_fences_detail(uint32_t *,uint32_t *,uint32_t *) __attribute__((weak_import));
extern "C" bool native_adreno_scanout_fences_detail(uint32_t *,uint32_t *,uint32_t *,const uint32_t *) __attribute__((weak_import));
#if defined(NATIVE_LEGACY_SURFACE_ID)
extern "C" bool native_adreno_take_scanout_fence(uint32_t,uint32_t,uint32_t,uint32_t,NativeGpuScanoutFence *) __attribute__((weak_import));
extern "C" unsigned native_adreno_poll_scanout_fence(const NativeGpuScanoutFence *) __attribute__((weak_import));
#endif
// The swap lifecycle: native_legacy_ring holds the newest native_legacy_ring_cap events (allocated at start: a static array of this size no longer fits the kernel's data segment), {[0] microseconds since boot (64 bit), [1] event << 56 | slot + 1 << 48 |
// swaps validated and not retired << 40 | GPU fences outstanding << 24 | the request's tag (24 bits)}. Events: 1 swap validated, 2 fence wait
// begun, 3 fence passed, 4 flipped to a slot, 5 latched, 6 retired, 7 offered to the GPU copy, 8 blank frame. native_legacy_snap is the 64
// events before the first swap whose validation to flip took over 100 ms (native_legacy_snap_count 1 once taken). native_legacy_swapstat:
// [0] swaps validated, [1] kicks, [2] kicks refused for a swap in flight (transferred), [3] refused while the display is not ready, [4] with no
// validated head, [5] direct flips refused for a latch in flight, [6] fence waits begun, [7] swaps that took the copy path, [8] blank frames,
// [9] flips, [10] latches, [11] retires, [12] validation to flip over 100 ms, [13] the longest (us), [14] their total (us), [15] most swaps
// validated and not yet retired.
extern "C" {volatile uint64_t native_legacy_center_half[2];}
extern "C" {volatile uint64_t (*native_legacy_ring)[2]=nullptr;volatile uint32_t native_legacy_ring_cap=0;volatile uint32_t native_legacy_ring_count;volatile uint64_t native_legacy_snap[64][2];volatile uint32_t native_legacy_snap_count;volatile uint32_t native_legacy_swapstat[16];}
// What the compositor presents and where each frame goes: swaps accepted with [0] plain 'BGRA', [1] one-plane compressed '&BGA', [2] half-float
// 'RGhA'; [3] swaps refused for the surface's format and [4] that format (the last one); frames [5] the display pipes fetch themselves (8-bit
// only), handed to the GPU client as [6] 8-bit and [7] half float, converted by the CPU as [8] 8-bit and [9] half float. A render server
// that takes the device for a virtual machine draws half float (QuartzCore's IOMFBDisplay::framebuffer_pixel_format), which the display pipes
// cannot fetch: every such frame costs one more full-screen pass.
extern "C" {volatile uint32_t native_legacy_formats[10];}
static inline void countFormat(unsigned index) {native_legacy_formats[index]=native_legacy_formats[index]+1;}
extern "C" uint32_t native_ufs_dpu_map(unsigned slot,const uint64_t *pages,unsigned count) __attribute__((weak_import));
extern "C" volatile uint32_t native_ufs_dpu_state __attribute__((weak_import));
static void noteSurface(OSObject *surface,IOMemoryDescriptor *memory)
{
    static OSObject *seen[4];
    native_legacy_surfaces[1]=native_legacy_surfaces[1]+1;
    for(OSObject *known:seen)if(known==surface)return;
    const unsigned k=native_legacy_surfaces[0];
    native_legacy_surfaces[0]=k+1;
    if(k>=4)return;
    seen[k]=surface;
    if(memory->prepare()!=kIOReturnSuccess)return;
    uint32_t segments=0;uint64_t largest=0;
    for(IOByteCount offset=0,length=0;offset<memory->getLength() && segments<100000;offset+=length,++segments) {
        if(!memory->getPhysicalSegment(offset,&length,kIOMemoryMapperNone) || !length)break;
        if(length>largest)largest=length;
    }
    memory->complete();
    native_legacy_surfaces[2+3*k]=uint32_t(memory->getLength());native_legacy_surfaces[3+3*k]=segments;native_legacy_surfaces[4+3*k]=uint32_t(largest>>10);
}
extern "C" void native_legacy_gpu_fallback_observed(int status);
// Swaps retired when the GPU client took the frame (before its copy finished), and copies that then failed after such a retirement.
extern "C" {volatile uint64_t native_legacy_early_retires,native_legacy_early_failures;}
// Swaps the family gave up on after waiting 5 s for them (cancelSwapsAfterTimeout).
extern "C" {volatile uint64_t native_legacy_swap_timeouts;}
// Display refresh tick (boot-arg vsync=<Hz>, 0 or absent: off). The original family sends the compositor's vsync message (type 5)
// through native_legacy_vsync_notify, the unchanged original sender, but only a platform subclass calls it from the panel's vblank and
// that subclass is not part of this port: without it the render server never saw a vsync. The GOP scanout has no vblank interrupt, so a
// work-loop timer stands in for it while at least one client has vsync notifications enabled. Events: 0 armed, 1 sent, 2 idle (no client),
// 3 late (deadline passed, cadence restarted), 4 started, 5 refresh properties reported at that rate.
extern "C" void native_legacy_vsync_notify(void *display,uint64_t timestamp,uint64_t continuousTime,uint64_t interval);
// The panel's refresh rate in Hz for the tick and the refresh properties below (0: none, the render server's own 1/60 s). By default
// boot-arg vsync; a platform may answer otherwise (its display device's mode).
extern "C" __attribute__((weak)) unsigned native_legacy_refresh_hz(void) {
    unsigned hz=0;PE_parse_boot_argn("vsync",&hz,sizeof(hz));return hz;
}
// The unchanged original setDisplayRefreshProperties: publishes IOMFBDisplayRefresh from slot 301 (getRefreshAttributes below).
extern "C" bool native_legacy_set_refresh_properties(void *display);
extern "C" void native_legacy_vsync_observed(unsigned event,unsigned hz);
extern "C" uint64_t mach_continuous_time(void);
extern "C" void flush_dcache64(addr64_t addr,unsigned count,int phys);
// 32-bit BGRA, plain ('BGRA') or in Apple's lossless-compressed spelling ('&BGA', one plane): the GPU that renders the surface here writes plain rows
// either way (no compression is implemented), so the bytes are the same.
static inline bool nativeBgra(uint32_t format,uint32_t planes) {
    return (format==0x42475241 && !planes) || (format==0x26424741 && planes<=1);
}
// 64-bit RGBA half float ('RGhA', one plane): iPadOS 27's render server picks it for this panel's framebuffer once a Metal device renders
// (every Metal frame was refused while only BGRA was taken). The copy converts it to the scanout's BGRA (convertHalfRows below).
static inline bool nativeHalf(uint32_t format,uint32_t planes) {return format==0x52476841 && !planes;}
static inline bool nativeScanoutFormat(uint32_t format,uint32_t planes) {return nativeBgra(format,planes) || nativeHalf(format,planes);}
// One byte per positive half bit pattern (32768); negative values and NaNs give 0, values of 1.0 and above 255.
static uint8_t *halfTable() {
    static uint8_t *table;
    if(table)return table;
    uint8_t *made=static_cast<uint8_t *>(IOMalloc(32768));
    if(!made)return nullptr;
    unsigned mode=1;PE_parse_boot_argn("fb-half",&mode,sizeof(mode));
    const uint16_t *thresholds=mode==2?native_half::kEncoded:native_half::kLinear;
    unsigned code=0;
    for(unsigned bits=0;bits<32768;++bits) {
        while(code<255 && bits>=thresholds[code])++code;
        made[bits]=(bits>=0x7c00)?(bits==0x7c00?255:0):uint8_t(code);
    }
    if(!__sync_bool_compare_and_swap(&table,(uint8_t *)nullptr,made))IOFree(made,32768);
    return table;
}
static inline uint32_t nativeHalfPixel(uint64_t value,const uint8_t *table) {
    auto channel=[table](uint32_t bits) -> uint32_t {return bits&0x8000?0:table[bits];};
    return 0xff000000u | (channel(uint16_t(value))<<16) |
           (channel(uint16_t(value>>16))<<8) | channel(uint16_t(value>>32));
}
// Rows of RGBA half floats to the scanout's BGRA rows (alpha opaque). Returns false when the table cannot be made or a row runs past either end.
static bool convertHalfRows(volatile void *dst,uint64_t dstLength,uint64_t dstStride,const void *src,uint64_t srcLength,uint64_t srcStride,
                            uint32_t width,uint32_t height) {
    const uint8_t *table=halfTable();
    if(!table || dstStride<uint64_t(width)*4 || srcStride<uint64_t(width)*8 || !height ||
       dstStride*(height-1)+uint64_t(width)*4>dstLength || srcStride*(height-1)+uint64_t(width)*8>srcLength)return false;
    for(uint32_t y=0;y<height;++y) {
        const uint64_t *in=reinterpret_cast<const uint64_t *>(static_cast<const uint8_t *>(src)+srcStride*y);
        volatile uint32_t *out=reinterpret_cast<volatile uint32_t *>(static_cast<volatile uint8_t *>(dst)+dstStride*y);
        for(uint32_t x=0;x<width;++x)out[x]=nativeHalfPixel(in[x],table);
    }
    return true;
}
#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS
// macOS: the family's swap-info sender (swap_info_notify_dispatch_gated, bound by the build) and this kernel's own async result
// sender (protected in IOUserClient.h).
extern "C" void native_legacy_swap_info_dispatch(void *display,void *blob);
IOReturn nativeSendAsyncResult(io_user_reference_t *reference,IOReturn result,io_user_reference_t *args,UInt32 count,IOOptionBits options)
    __asm("__ZN12IOUserClient28sendAsyncResult64WithOptionsEPyiS0_jj");
// IOMobileFramebufferLegacy::hotPlug_notify(unsigned long long) (macOS): the digital out state IOMobileFramebufferGetDigitalOutState answers.
extern "C" void native_legacy_hotplug_notify(void *display,uint64_t state);
// The request fields validateSwap reads (rectangles, layer masks, options, dimensions, surfaces), for the rejection report of the board probe.
extern "C" const unsigned native_legacy_request_layout[6]={kRequestRect0,kRequestRect1,kRequestMasks,kRequestOptions,kRequestDims,kRequestSurfaces};
#endif
#if (defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS) || defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
// IOAVFamily supplies the serialization of the single hardware timing and
// color mode that IOMobileFramebuffer asks for through the registry.
extern "C" OSObject *native_legacy_ioav_timing(const void *data,uint32_t standardType,uint32_t timingStandard);
extern "C" void native_legacy_ioav_timing_colors(OSObject *timing,OSArray *colors);
extern "C" OSObject *native_legacy_ioav_color(uint32_t standardType,uint32_t depth,uint32_t encoding,uint32_t range,uint32_t eotf,
    uint32_t colorimetry,bool,const OSDictionary *,const OSDictionary *,const OSDictionary *,const OSSet *);
// IOAVElement: its ID (u64) and score (u32); the byte after the score marks an invalid score (IOAVElement::init clears the ID,
// copyProperties reads all three, hasValidScore tests the byte, 26C5035r).
static constexpr unsigned kIOAVElementID=16,kIOAVElementScore=24;
static constexpr uint64_t kDisplayColorID=100,kDisplayTimingID=1000;
#endif
class NativeLegacyDisplay;
static NativeLegacyDisplay *gDirectDisplay=nullptr;
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
static bool gPanelDmaLeftReady;
extern "C" bool native_legacy_dp_debug() {
    static int enabled=-1;
    int state=__atomic_load_n(&enabled,__ATOMIC_RELAXED);
    if(state<0) {
        unsigned mode=0;
        state=PE_parse_boot_argn("uke-dp-debug",&mode,sizeof(mode)) && mode==1;
        __atomic_store_n(&enabled,state,__ATOMIC_RELAXED);
    }
    return state!=0;
}

extern "C" bool native_legacy_panel_dma_left_ready() {
    return __atomic_load_n(&gPanelDmaLeftReady,__ATOMIC_ACQUIRE);
}
#endif
// The hard IRQ queues one coalesced callout. The callout enters the display
// gate in thread context. The spin lock protects the registered owner.
static IOSimpleLock *gFenceIrqLock=nullptr;
static thread_call_t gFenceIrqCall=nullptr;
static NativeLegacyDisplay *gFenceIrqOwner=nullptr;
static bool gFenceIrqWaiting=false;
extern "C" {volatile uint32_t native_legacy_fence_irq_stats[5];}
extern "C" void native_legacy_gpu_fence_irq(void) {
    // IRQ seen, callout submissions, IRQ retries, timer retries, gated entries.
    __atomic_store_n(&native_legacy_fence_irq_stats[0],1,__ATOMIC_RELAXED);
    IOSimpleLock *lock=__atomic_load_n(&gFenceIrqLock,__ATOMIC_ACQUIRE);
    if(!lock)return;
    const auto state=IOSimpleLockLockDisableInterrupt(lock);
    if(gFenceIrqWaiting) {
        __atomic_fetch_add(&native_legacy_fence_irq_stats[1],1,__ATOMIC_RELAXED);
        thread_call_enter(gFenceIrqCall);
    }
    IOSimpleLockUnlockEnableInterrupt(lock,state);
}
extern "C" void native_legacy_direct_snapshot(void);
class NativeLegacyDisplay : public IOMobileFramebufferLegacy {
    OSDeclareDefaultStructors(NativeLegacyDisplay)
    IOMemoryMap *bootMapping=nullptr;
    void *shadow=nullptr;uint64_t shadowBytes=0;bool shadowValid=false;
    bool primary=false;
    bool logicalPM=false;
    bool transferred=false;
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
    bool external=false;
    NativeExternalDisplayLink externalLink={};
    bool externalAccepting=false;
    unsigned externalFrames=0, externalRejected=0, externalFailures=0;
    const OriginalLegacySwapRequest *externalLatch=nullptr;
    uint64_t externalCopyUs=0, externalLatchUs=0, externalLastPresented=0;
    uint64_t externalSubmitWaitUs=0, externalFenceWaitUs=0;
    bool externalDirectXr10=false,externalSubmitted=false;
    uint32_t externalFormat=0;
    bool externalLatchCancelled=false;
    thread_call_t externalCopyCall=nullptr;
    struct ExternalFrame {
        NativeLegacyRect source{},target{};
        uint64_t offset=0,stride=0;
        uint32_t format=0;
    };
    struct ExternalCopy {
        ExternalFrame frame{};
        IOMemoryDescriptor *source=nullptr;
        unsigned sequence=0;
        uint64_t started=0, finished=0;
        uint64_t mapUs=0, invalidateUs=0, blitUs=0, queueUs=0;
        IOReturn status=kIOReturnNotReady;
        bool done=false;
    } externalCopy;
    static constexpr uint32_t kExternalFramebufferID=0x12;
    static constexpr unsigned kExternalMinScaleFraction=2,kExternalMaxScale=2;

    bool publishExternalCapabilities() {
        OSDictionary *scaling=OSDictionary::withCapacity(2);
        // With XR10 direct scanout the native page buffers can retain their
        // contents and QuartzCore can accumulate damage per buffer. Keep the
        // assembly requirement for the conversion path and before link setup.
        const bool ok=scaling && publishOneLayer(!externalLink.submitXr10) && publishSourceLimits(true) &&
            putNumber(scaling,"RGBLayer_MinScaleFraction",kExternalMinScaleFraction) &&
            putNumber(scaling,"RGBLayer_MaxScale",kExternalMaxScale) && setProperty("IOMFBScalingLimits",scaling) &&
            // Reload scaling on HPD. Keep QuartzCore's established format negotiation.
            setProperty("IOMFBHotplugKeysChangedKey",kOSBooleanTrue);
        OSSafeReleaseNULL(scaling);
        return ok;
    }

    unsigned externalRefresh() const {
        const auto &l=externalLink;
        const uint64_t totals=uint64_t(l.width+l.hfront+l.hsync+l.hback)*(l.height+l.vfront+l.vsync+l.vback);
        return totals?unsigned((uint64_t(l.pixelKHz)*1000+totals/2)/totals):0;
    }

    bool publishExternalIdentity(const NativeExternalDisplayLink &link) {
        if(!link.edid || link.edidBytes<128)return false;
        const auto *edid=link.edid;
        uint32_t serial=0;
        memcpy(&serial,edid+12,sizeof(serial));
        SHA256_CTX hash;
        uint8_t digest[SHA256_DIGEST_LENGTH];
        constexpr char domain[]="UniXNU DisplayPort EDID";
        SHA256_Init(&hash);
        SHA256_Update(&hash,domain,sizeof(domain));
        // A serial identifies the monitor across changes to modes or
        // adapters. Otherwise use its base EDID without extension count
        // and checksum, which can change when an extension cannot be read.
        if(serial && serial!=UINT32_MAX)SHA256_Update(&hash,edid+8,8);
        else SHA256_Update(&hash,edid,126);
        SHA256_Final(digest,&hash);
        digest[6]=(digest[6]&0x0f)|0x80; // UUIDv8, custom name-derived payload.
        digest[8]=(digest[8]&0x3f)|0x80;
        uuid_string_t uuid;
        uuid_unparse_upper(digest,uuid);
        return setProperty("IOMFBUUID",uuid);
    }

    void publishHotplug(bool connected) {
        auto *self=reinterpret_cast<unsigned char *>(this);
        const uint32_t state=connected;
        memcpy(self+kLegacyDigitalState,&state,sizeof(state));
        setProperty("IOMFBDisplayConnected",connected);
        // Same two scalar words as the original 24A446 AP hot-plug sender,
        // using the notification list from the Legacy family's registration.
        unsigned listeners=0;
        void *head=nullptr;
        memcpy(&head,self+kLegacyHpdClients,sizeof(head));
        for(auto *node=static_cast<unsigned char *>(head);node;) {
            unsigned char *next=nullptr;
            memcpy(&next,node,sizeof(next));
            uint64_t arguments[2]={state,0};
            native_legacy_send_notification(reinterpret_cast<uint64_t *>(node+0x18),kIOReturnSuccess,arguments,2,1);
            ++listeners;
            node=next;
        }
        messageClients(kIOMessageServicePropertyChange);
        if(native_legacy_dp_debug())printf("[dp desktop] hotplug=%u id=%u listeners=%u\n",state,kExternalFramebufferID,listeners);
    }

    IOReturn updateExternal(const NativeExternalDisplayLink *link) {
        if(!link) {
            if(!externalAccepting)return kIOReturnSuccess;
            externalAccepting=false;
            drainExternalCopy();
            OriginalLegacyStateRequest power={0,0,0,0,1,{}};
            applyStateRequest(&power,false);
            clearFenceWait();
            transferred=false;
            for(auto &entry: validated)entry=nullptr;
            stopVsync();
            publishHotplug(false);
            if(native_legacy_dp_debug())printf("[dp desktop] disconnected frames=%u rejected=%u failures=%u\n",externalFrames,externalRejected,externalFailures);
            // A registered client may still query the last mode while it
            // processes disconnect. Only the live board callbacks expire.
            externalLink.owner=nullptr;
            externalLink.acquire=nullptr;
            externalLink.submit=nullptr;
            externalLink.poll=nullptr;
            externalLink.submitSurface=nullptr;
            externalLink.submitXr10=nullptr;
            return kIOReturnSuccess;
        }
        if(externalAccepting || !link->width || !link->height || !link->acquire || !link->submit || !link->poll)return kIOReturnNotReady;
        externalLink=*link;
        externalLink.edid=nullptr;
        if(!replaceDefaultSurface(link->width,link->height)) {
            externalLink={};
            printf("[dp desktop] default IOSurface allocation failed\n");
            return kIOReturnNoMemory;
        }
        installBootDimensions(link->width,link->height);
        uint32_t width=0,height=0;getDisplayDimensions(&width,&height);
        if(width!=link->width || height!=link->height){externalLink={};return kIOReturnUnsupported;}
        auto *edid=link->edidBytes?OSData::withBytes(link->edid,link->edidBytes):nullptr;
        if(edid) {
            setProperty("IODisplayEDID",edid);
            edid->release();
        } else removeProperty("IODisplayEDID");
        setProperty("DisplayWidth",width,32);
        setProperty("DisplayHeight",height,32);
        if(!publishDisplayAttributes(width,height,link) || !publishExternalIdentity(*link) ||
           !publishExternalCapabilities()) {
            externalLink={};
            printf("[dp desktop] mode or monitor identity publication failed\n");
            return kIOReturnNoResources;
        }
        externalFrames=externalRejected=externalFailures=0;
        externalLastPresented=0;
        externalAccepting=true;
        announcePoweredByFirmware();
        native_legacy_set_refresh_properties(this);
        startVsync();
        printf("[dp desktop] mode=%ux%u pixel=%u edid=%u refresh=%u\n",
               width,height,link->pixelKHz,link->edidBytes,externalRefresh());
        if(native_legacy_dp_debug())printf("[dp desktop] caps hotplug reload=1 scale min=1/%u max=%u\n",
               kExternalMinScaleFraction,kExternalMaxScale);
        publishHotplug(true);
        return kIOReturnSuccess;
    }

    bool externalFrameLayout(const OriginalLegacySwapRequest *request,OSObject *surface,
                             IOMemoryDescriptor *memory,ExternalFrame &frame,unsigned &reason) {
        const auto *bytes=reinterpret_cast<const unsigned char *>(request);
        memcpy(&frame.source,bytes+kRequestRect0,sizeof(frame.source));
        memcpy(&frame.target,bytes+kRequestRect1,sizeof(frame.target));
        uint32_t options[3]={};
        memcpy(options,bytes+kRequestOptions,sizeof(options));
        uint32_t dims[2]={};
        memcpy(dims,bytes+kRequestDims,sizeof(dims));
        const uint64_t width=native_legacy_surface_width(surface),height=native_legacy_surface_height(surface);
        reason=3;
        if(width>16384 || height>16384 || dims[0]!=externalLink.width || dims[1]!=externalLink.height ||
           options[0] || options[1] || options[2] ||
           !frame.source.fits(uint32_t(width),uint32_t(height)) ||
           !frame.target.fits(externalLink.width,externalLink.height))return false;

        reason=4;
        frame.format=native_legacy_surface_format(surface);
        const uint32_t planes=native_legacy_surface_planes(surface);
        const bool packedXR=frame.format==0x62336138 && planes==2;
        const bool half=nativeHalf(frame.format,planes);
        if(!memory || !memory->metaCast("IOMemoryDescriptor") ||
           !(packedXR || half || nativeBgra(frame.format,planes)))return false;
        uint64_t length=native_legacy_surface_allocation(surface);
        if(length>UINT32_MAX || length>memory->getLength())return false;
        frame.stride=native_legacy_surface_stride(surface);
        if(packedXR) {
            frame.offset=native_legacy_surface_plane_base(surface,0);
            frame.stride=native_legacy_surface_plane_stride(surface,0);
            uint64_t alphaOffset=native_legacy_surface_plane_base(surface,1);
            // The GPU bridge's linear layout for b3a8 without plane rows.
            if(!frame.stride)frame.stride=(width*4+63)&~uint64_t(63);
            if(!alphaOffset) {
                const uint64_t alphaStride=(width+63)&~uint64_t(63);
                if(frame.offset>length || (frame.stride+alphaStride)<frame.stride ||
                   (frame.stride+alphaStride)>(length-frame.offset)/height)return false;
                alphaOffset=frame.offset+frame.stride*height;
            }
            if(alphaOffset<=frame.offset || alphaOffset>length)return false;
            length=alphaOffset; // Never read the alpha plane as color.
        }
        const unsigned pixelBytes=half?8:4;
        if(frame.offset>length || (frame.offset%pixelBytes) || (frame.stride%pixelBytes) ||
           !native_legacy_external_bounds(uint32_t(width),uint32_t(height),pixelBytes,
                                          frame.stride,length-frame.offset))return false;
        reason=0;
        return true;
    }

    IOReturn copyExternal(ExternalCopy &job) {
        const auto &frame=job.frame;
        const bool debug=job.started!=0;
        const uint32_t width=externalLink.width,height=externalLink.height;
        if(job.source && frame.format==0x62336138 && externalLink.submitXr10) {
            const uint64_t start=frame.offset+uint64_t(frame.source.y)*frame.stride+uint64_t(frame.source.x)*4;
            const uint64_t submitStart=debug?nowUs():0;
            const auto status=externalLink.submitXr10(externalLink.owner,job.source,uint32_t(start),
                uint32_t(frame.stride),frame.source.width,frame.source.height,
                {frame.target.width,frame.target.height,frame.target.x,frame.target.y});
            if(debug)job.queueUs=nowUs()-submitStart;
            return status;
        }
        if(job.source && externalLink.submitSurface && nativeBgra(frame.format,0) &&
           frame.source.width==frame.target.width && frame.source.height==frame.target.height) {
            const uint64_t start=frame.offset+uint64_t(frame.source.y)*frame.stride+uint64_t(frame.source.x)*4;
            if(!(start&63) && !(frame.stride&63) && frame.stride<=0xffff) {
                const uint64_t submitStart=debug?nowUs():0;
                const auto status=externalLink.submitSurface(externalLink.owner,job.source,
                    uint32_t(start),uint32_t(frame.stride),{frame.target.width,frame.target.height,frame.target.x,frame.target.y});
                if(debug)job.queueUs=nowUs()-submitStart;
                return status;
            }
        }
        void *pixels=nullptr;uint32_t pitch=0,length=0;
        auto status=externalLink.acquire(externalLink.owner,&pixels,&pitch,&length);
        if(status!=kIOReturnSuccess)return status;
        if(!pixels || (reinterpret_cast<uintptr_t>(pixels)&3) || (pitch&3) ||
           !native_legacy_external_bounds(width,height,4,pitch,length))return kIOReturnBadArgument;
        if(!job.source) {
            if(!native_legacy_fill_pixels(pixels,length,pitch,width,height,0xff000000U))return kIOReturnBadArgument;
            return externalLink.submit(externalLink.owner);
        }
        auto *memory=job.source;
        const uint64_t mapStart=debug?nowUs():0;
        auto *map=memory->map(kIOMapAnywhere|kIOMapReadOnly|kIOMapCopybackCache);
        if(!map || !map->getVirtualAddress() || map->getLength()<memory->getLength() || map->getLength()>UINT32_MAX) {
            OSSafeReleaseNULL(map);
            return kIOReturnNoMemory;
        }
        const uint64_t mapped=debug?nowUs():0;
        if(debug)job.mapUs=mapped-mapStart;
        const auto address=map->getVirtualAddress();
        const unsigned pixelBytes=frame.format==0x52476841?8:4;
        // Only synchronize the rectangle read from plane 0. The width, offset
        // and rows were bounded against the source allocation under the gate.
        const uint64_t first=frame.offset+frame.source.y*frame.stride+uint64_t(frame.source.x)*pixelBytes;
        const uint64_t span=(frame.source.height-1)*frame.stride+uint64_t(frame.source.width)*pixelBytes;
        // Uke's ArmCpu registers no outer cache callback. The prepared
        // kernel mapping can use the same PoC maintenance in one range,
        // avoiding a physical lookup and barrier on every 4 KiB page.
        FlushPoC_DcacheRegion(address+first,unsigned(span));
        const uint64_t invalidated=debug?nowUs():0;
        if(debug)job.invalidateUs=invalidated-mapped;
        const auto *source=reinterpret_cast<const void *>(address+frame.offset);
        if(job.sequence && frame.format==0x62336138 &&
           (job.sequence<=6 || job.sequence%120<=1)) {
            unsigned zero=0,lit=0;
            for(unsigned y=0;y<9;++y) {
                const auto *row=reinterpret_cast<const uint32_t *>(address+frame.offset+
                    (frame.source.y+(2*y+1)*frame.source.height/18)*frame.stride)+frame.source.x;
                for(unsigned x=0;x<16;++x) {
                    const uint32_t color=row[(2*x+1)*frame.source.width/32]&0x3fffffffU;
                    zero+=color==0;
                    lit+=(native_legacy_xr10_to_bgra(color)&0xffffffU)!=0;
                }
            }
            printf("[dp desktop] XR10 input frame=%u source=%u,%u %ux%u target=%u,%u %ux%u offset=%llu pitch=%llu zero=%u/144 nonblack=%u/144\n",
                   job.sequence,frame.source.x,frame.source.y,frame.source.width,frame.source.height,
                   frame.target.x,frame.target.y,frame.target.width,frame.target.height,
                   frame.offset,frame.stride,zero,lit);
        }
        if(!frame.target.covers(width,height))
            native_legacy_external_black_border(pixels,pitch,width,height,frame.target);
        if(frame.format==0x62336138 && 2*frame.source.width==3*frame.target.width &&
           2*frame.source.height==3*frame.target.height) {
            native_legacy_external_xr10_downscale(pixels,pitch,frame.target,source,frame.stride,frame.source);
        } else if(frame.format==0x62336138) {
            native_legacy_external_rectangle<uint32_t>(pixels,pitch,frame.target,source,frame.stride,
                frame.source,native_legacy_xr10_to_bgra);
        } else if(frame.format==0x52476841) {
            const uint8_t *table=halfTable();
            if(!table){map->release();return kIOReturnNoMemory;}
            native_legacy_external_rectangle<uint64_t>(pixels,pitch,frame.target,source,frame.stride,frame.source,
                [table](uint64_t value){return nativeHalfPixel(value,table);});
        } else {
            native_legacy_external_rectangle<uint32_t>(pixels,pitch,frame.target,source,frame.stride,
                frame.source,[](uint32_t value){return value;});
        }
        if(debug)job.blitUs=nowUs()-invalidated;
        map->release();
        const uint64_t submitStart=debug?nowUs():0;
        const auto result=externalLink.submit(externalLink.owner);
        if(debug)job.queueUs=nowUs()-submitStart;
        return result;
    }

    static void externalCopyWorker(thread_call_param_t owner,thread_call_param_t) {
        auto *display=static_cast<NativeLegacyDisplay *>(owner);
        auto &job=display->externalCopy;
        job.status=display->copyExternal(job);
        if(job.started)job.finished=nowUs();
        // Do not enter the framebuffer gate here. Disconnect drains the call
        // under that gate before taking the AUX session and buffers away.
        __atomic_store_n(&job.done,true,__ATOMIC_RELEASE);
    }

    void drainExternalCopy() {
        if(latchTimer)latchTimer->cancelTimeout();
        if(externalCopyCall)thread_call_cancel_wait(externalCopyCall);
        OSSafeReleaseNULL(externalCopy.source);
        externalLatch=nullptr;
    }

    void kickExternal() {
        if(!externalAccepting || transferred || externalLatch || !fenceTimer || !latchTimer || !externalCopyCall)return;
        const auto *request=pendingSwapRequest();
        if(!isValidated(request))return;
        OSObject *surface=nullptr;
        memcpy(&surface,reinterpret_cast<const unsigned char *>(request)+kRequestSurfaces,sizeof(surface));
        const bool debug=native_legacy_dp_debug();
        const bool trace=&native_gpu_trace_enabled && native_gpu_trace_enabled();
        const bool timing=debug || trace;
        const uint64_t fenceStart=timing && fenceFor==request?fenceSince:0;
        if(surface && !gpuWrote(request)){transferred=true;return;}
        if(timing) {
            uint64_t fenceNs=0;
            if(fenceStart)absolutetime_to_nanoseconds(mach_absolute_time()-fenceStart,&fenceNs);
            externalFenceWaitUs=fenceNs/1000;
            externalSubmitWaitUs=sinceValidated(request);
        }
        externalCopy={};
        if(debug)externalCopy.sequence=externalFrames+1;
        if(surface) {
            auto *memory=native_legacy_surface_descriptor(surface);
            unsigned reason=0;
            if(!externalFrameLayout(request,surface,memory,externalCopy.frame,reason))return;
            memory->retain();
            externalCopy.source=memory;
            if(debug && !externalFrames) {
                const auto &frame=externalCopy.frame;
                const auto &src=frame.source;const auto &dst=frame.target;
                printf("[dp desktop] frame layout format=%08x src=%u,%u %ux%u dst=%u,%u %ux%u offset=%llu stride=%llu\n",
                       frame.format,src.x,src.y,src.width,src.height,dst.x,dst.y,dst.width,dst.height,frame.offset,frame.stride);
            }
        }
        externalLatch=request;
        externalLatchCancelled=false;
        externalFormat=surface?native_legacy_surface_format(surface):0;
        externalSubmitted=false;
        externalDirectXr10=externalFormat==0x62336138 && externalLink.submitXr10;
        externalCopy.started=timing?nowUs():0;
        transferred=true;
        thread_call_enter(externalCopyCall);
        latchTimer->setTimeoutUS(externalDirectXr10?500:2000);
    }

    void pollExternal() {
        if(!externalAccepting || !externalLatch)return;
        if(!externalSubmitted) {
            if(!__atomic_load_n(&externalCopy.done,__ATOMIC_ACQUIRE)) {
                latchTimer->setTimeoutUS(externalDirectXr10?500:2000);return;
            }
            OSSafeReleaseNULL(externalCopy.source);
            if(externalCopy.status!=kIOReturnSuccess) {
                if(++externalFailures<=8)printf("[dp desktop] worker copy failed status=%x\n",externalCopy.status);
                externalLatch=nullptr;
                transferred=false;
                return;
            }
            externalSubmitted=true;
            if(externalCopy.started) {
                externalLatchUs=externalCopy.finished;
                externalCopyUs=externalCopy.finished-externalCopy.started;
            }
        }
        const auto status=externalLink.poll(externalLink.owner);
        if(status==kIOReturnBusy) {latchTimer->setTimeoutUS(externalDirectXr10?500:1000);return;}
        const auto *request=externalLatch;
        externalLatch=nullptr;
        if(status!=kIOReturnSuccess) {
            if(++externalFailures<=8)printf("[dp desktop] latch failed status=%x\n",status);
            return;
        }
        if(externalLatchCancelled || !isValidated(request) || pendingSwapRequest()!=request) {
            transferred=false;
            kickSwapQueue();
            return;
        }
        ++externalFrames;
        if(externalCopy.started) {
            const uint64_t presented=nowUs();
            const uint64_t gap=externalLastPresented?presented-externalLastPresented:0;
            externalLastPresented=presented;
            if(&native_gpu_trace_enabled && native_gpu_trace_enabled()) {
                gpuTraceEvent(GpuTraceDisplayLatch,0,traceId(request),0,(presented-externalLatchUs)*1000,0,0,
                              externalCopyUs,externalFenceWaitUs,externalSubmitWaitUs,gap,externalFormat,externalFrames);
            }
            if(native_legacy_dp_debug() && (externalFrames<=4 || externalFrames%120==0))
                printf("[dp desktop] presented frames=%u swap=%llu format=%08x copy_us=%llu latch_us=%llu map_us=%llu "
                       "src_cache_us=%llu blit_us=%llu queue_us=%llu admitted_us=%llu fence_us=%llu gap_us=%llu\n",
                    externalFrames,traceId(request),externalFormat,externalCopyUs,presented-externalLatchUs,
                    externalCopy.mapUs,externalCopy.invalidateUs,externalCopy.blitUs,externalCopy.queueUs,
                    externalSubmitWaitUs,externalFenceWaitUs,gap);
        }
        finishTransfer(request,true);
    }
#endif
    // Every request the validator accepted and the family has not retired yet. A client may submit swap N+1 while swap N is still on the GPU
    // (int-131: swap 3 was validated during swap 2's GPU copy and one remembered pointer lost swap 2, which then never retired and left
    // every wait on it busy), so more than one can be pending.
    const OriginalLegacySwapRequest *validated[8]={};
    bool isValidated(const OriginalLegacySwapRequest *request) const {
        if(!request)return false;
        for(auto entry: validated)if(entry==request)return true;
        return false;
    }
    void removeValidated(const OriginalLegacySwapRequest *request) {
        if(fenceFor==request) {
            // The already armed timer can still inspect the next queue head.
            setFenceIrqWait(false);fenceFor=nullptr;
        }
        for(unsigned i=0;i<8;++i)if(validated[i]==request){validated[i]=nullptr;validatedAt[i]=0;traceRequestIds[i]=0;}
    }
    uint64_t traceRequestIds[8];
    uint64_t traceNextRequest=0;
    uint64_t traceId(const OriginalLegacySwapRequest *request) {
        if(!request)return 0;
        for(unsigned i=0;i<8;++i)if(validated[i]==request) {
            if(!traceRequestIds[i])traceRequestIds[i]=++traceNextRequest;
            // The panel and DisplayPort instances each number their own requests.
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
            if(external)return traceRequestIds[i] | (uint64_t(1)<<32);
#endif
            return traceRequestIds[i];
        }
        return 0;
    }
    uint64_t validatedAt[8];   // no initializer: IOKit objects are allocated zeroed, and a member memset would push the constructor's call to the original C2 out of the binding check's window
#if defined(NATIVE_LEGACY_SURFACE_ID)
    NativeGpuScanoutFence swapFences[8];
#endif
    static uint64_t nowUs() {uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);return ns/1000;}
    unsigned validatedCount() const {unsigned n=0;for(auto entry: validated)if(entry)++n;return n;}
    void stat(unsigned index) {native_legacy_swapstat[index]=native_legacy_swapstat[index]+1;}
    void note(unsigned event,int slot,const OriginalLegacySwapRequest *request) {
        if(&native_gpu_trace_enabled && native_gpu_trace_enabled()) {
            OSObject *surface=nullptr;
            if(request)memcpy(&surface,reinterpret_cast<const unsigned char *>(request)+kRequestSurfaces,sizeof(surface));
            IOMemoryDescriptor *memory=surface?native_legacy_surface_descriptor(surface):nullptr;
            uint64_t physical=0;
            // Validation precedes prepare(). Only a retained direct slot owns wired pages.
            for(const auto &wired:directSlots)if(wired.surface==surface && wired.memory==memory){physical=wired.physical;break;}
            uint64_t surfaceId=0,callerThread=0,callerPid=0;
#if defined(NATIVE_LEGACY_SURFACE_ID)
            if(event==1) {
                if(surface && surface->metaCast("IOSurface"))surfaceId=native_legacy_surface_id(surface);
                callerThread=thread_tid(current_thread());callerPid=proc_selfpid();
            }
#endif
            gpuTraceEvent(GpuTraceDisplay,0,traceId(request),event,uint64_t(uintptr_t(request)),uint64_t(uintptr_t(surface)),physical,
                          slot,shownSlot,pendingSlot,validatedCount(),surfaceId,callerThread,callerPid);
            if(surface && (event==1 || event==4))gpuTraceEvent(GpuTraceDisplaySurface,0,traceId(request),physical,native_legacy_surface_width(surface),
                native_legacy_surface_height(surface),native_legacy_surface_stride(surface),native_legacy_surface_format(surface),
                native_legacy_surface_allocation(surface),memory?memory->getLength():0);
        }
        uint32_t submitted=0,retired=0;uint32_t outstanding=0;
        if(&native_adreno_fences && native_adreno_fences(&submitted,&retired)){const int32_t d=int32_t(submitted-retired);outstanding=d>0?(d>255?255:uint32_t(d)):0;}
        if(!native_legacy_ring_cap)return;
        const uint32_t n=native_legacy_ring_count;volatile uint64_t *at=native_legacy_ring[n&(native_legacy_ring_cap-1)];
        at[0]=nowUs();
        at[1]=uint64_t(event)<<56|uint64_t(slot+1)<<48|uint64_t(validatedCount()&255)<<40|uint64_t(outstanding)<<24|((uintptr_t(request)>>4)&0xffffff);
        native_legacy_ring_count=n+1;
    }
    // Microseconds since this request was validated, 0 when it is not tracked.
    uint64_t sinceValidated(const OriginalLegacySwapRequest *request) const {
        for(unsigned i=0;i<8;++i)if(validated[i]==request && validatedAt[i])return nowUs()-validatedAt[i];
        return 0;
    }
    void noteFlipDelay(const OriginalLegacySwapRequest *request) {
        const uint64_t us=sinceValidated(request);
        if(!us)return;
        native_legacy_swapstat[14]=native_legacy_swapstat[14]+uint32_t(us);
        if(us>native_legacy_swapstat[13])native_legacy_swapstat[13]=uint32_t(us>0xffffffffull?0xffffffffull:us);
        if(us>100000) {
            stat(12);
            if(!native_legacy_snap_count && native_legacy_ring_cap) {
                const uint32_t n=native_legacy_ring_count;
                for(unsigned i=0;i<64;++i) {
                    const uint32_t from=n>=64?n-64+i:i;
                    const uint32_t mask=native_legacy_ring_cap-1;native_legacy_snap[i][0]=from<n?native_legacy_ring[from&mask][0]:0;native_legacy_snap[i][1]=from<n?native_legacy_ring[from&mask][1]:0;
                }
                native_legacy_snap_count=1;
            }
        }
    }
    void addValidated(const OriginalLegacySwapRequest *request,const NativeGpuScanoutFence &producer) {
        if(isValidated(request))return;
        unsigned slot=0;
        for(unsigned i=0;i<8;++i)if(!validated[i]){slot=i;break;}
        validated[slot]=request;
        validatedAt[slot]=nowUs();
        traceRequestIds[slot]=0;
#if defined(NATIVE_LEGACY_SURFACE_ID)
        swapFences[slot]=producer;
#else
        (void)producer;
#endif
    }
    const OriginalLegacySwapRequest *gpuRequest=nullptr;
    uint64_t gpuTraceRequest=0;
    uint64_t gpuLength=0;
    bool gpuBypass=false;
    // The swap of the frame the GPU client is copying already retired (boot-arg early-retire, default 1). Retiring the offered
    // swap releases the frame shown before it, whose copy has finished (transferred held this one back); the offered frame itself stays
    // in use until the next swap retires, so the compositor never writes a frame the GPU is still reading.
    bool gpuRetired=false;
    // How a half-float surface is encoded (boot-arg fb-half=2: values already sRGB-encoded), as the GPU client converts it.
    static uint32_t halfOfferFormat() {
        unsigned mode=1;PE_parse_boot_argn("fb-half",&mode,sizeof(mode));
        return mode==2?NGP_RGBA16F_ENCODED:NGP_RGBA16F_LINEAR;
    }
    // The refresh tick runs on the family's work loop, the loop of the command gate that registers and removes the vsync clients, so the
    // client queue (kLegacyVsyncClients) never changes while the sender walks it.
    IOTimerEventSource *vsyncTimer=nullptr;
    uint64_t vsyncInterval=0,vsyncNext=0;
    unsigned vsyncHz=0;
    bool vsyncArmed=false;
    // Direct scanout state, used on the work loop only. DPU 9.2 inside the MDP block (0xae01000): VIG 0 and 1 at 0x4000 and 0x6000 (source
    // address 0 at +0x14, stride 0 at +0x24; VIG 1 takes the right half through its own source x), CTL 0 at 0x15000 (flush at +0x18, VIG 0
    // and 1 are bits 0 and 1). i562: a flush of the two pipes latched within 5.4 ms with no start (the panel refreshes by itself).
    struct DirectSlot {OSObject *surface;IOMemoryDescriptor *memory;uint32_t iova;uint64_t used,physical;};
    static constexpr unsigned kDirectSlots=4;
    DirectSlot directSlots[kDirectSlots]={};
    IOMemoryMap *mdpMap=nullptr;
    volatile uint32_t *mdp=nullptr;
    uint64_t *directPages=nullptr;
    IOTimerEventSource *latchTimer=nullptr;
    const OriginalLegacySwapRequest *latchRequest=nullptr;
    uint64_t latchStart=0,directClock=0;
    int shownSlot=-1,pendingSlot=-1;
    uint32_t shownStride=0;
    // Keep the first successful fence snapshot for this request across pending and busy polls.
    const OriginalLegacySwapRequest *fenceFor=nullptr;
    uint32_t fenceTarget=0;
    uint64_t fenceSince=0;
    bool fenceCaptured=false,fenceSlow=false;
    IOTimerEventSource *fenceTimer=nullptr;
    IOWorkLoop *fenceIrqLoop=nullptr;
    static void deliverFenceIrq(thread_call_param_t,thread_call_param_t) {
        IOSimpleLock *lock=__atomic_load_n(&gFenceIrqLock,__ATOMIC_ACQUIRE);
        const auto state=IOSimpleLockLockDisableInterrupt(lock);
        NativeLegacyDisplay *display=gFenceIrqWaiting?gFenceIrqOwner:nullptr;
        IOWorkLoop *loop=display?display->fenceIrqLoop:nullptr;
        if(display){display->retain();loop->retain();}
        IOSimpleLockUnlockEnableInterrupt(lock,state);
        if(!display)return;
        loop->runAction([](OSObject *owner,void *expected,void *,void *,void *)->IOReturn {
            auto *display=static_cast<NativeLegacyDisplay *>(owner);
            __atomic_fetch_add(&native_legacy_fence_irq_stats[4],1,__ATOMIC_RELAXED);
            if(display->fenceIrqLoop==expected)display->fenceTick(true);
            return kIOReturnSuccess;
        },display,loop);
        loop->release();display->release();
    }
    void startFenceIrq(IOWorkLoop *loop) {
        IOSimpleLock *lock=__atomic_load_n(&gFenceIrqLock,__ATOMIC_ACQUIRE);
        if(!lock) {
            IOSimpleLock *newLock=IOSimpleLockAlloc();
            if(!newLock)return;
            if(__atomic_compare_exchange_n(&gFenceIrqLock,&lock,newLock,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))
                lock=newLock;
            else IOSimpleLockFree(newLock);
        }
        thread_call_t call=thread_call_allocate_with_options(&NativeLegacyDisplay::deliverFenceIrq,nullptr,
            THREAD_CALL_PRIORITY_KERNEL_HIGH,THREAD_CALL_OPTIONS_ONCE);
        if(!call)return;
        const auto state=IOSimpleLockLockDisableInterrupt(lock);
        if(!gFenceIrqOwner) {
            if(!gFenceIrqCall){gFenceIrqCall=call;call=nullptr;}
            retain();loop->retain();
            fenceIrqLoop=loop;gFenceIrqOwner=this;
        }
        IOSimpleLockUnlockEnableInterrupt(lock,state);
        if(call)thread_call_free(call);
    }
    void stopFenceIrq() {
        IOWorkLoop *loop=fenceIrqLoop;
        if(!loop)return;
        loop->runAction([](OSObject *owner,void *,void *,void *,void *)->IOReturn {
            auto *display=static_cast<NativeLegacyDisplay *>(owner);
            IOSimpleLock *lock=__atomic_load_n(&gFenceIrqLock,__ATOMIC_ACQUIRE);
            const auto state=IOSimpleLockLockDisableInterrupt(lock);
            gFenceIrqWaiting=false;gFenceIrqOwner=nullptr;display->fenceIrqLoop=nullptr;
            IOSimpleLockUnlockEnableInterrupt(lock,state);
            return kIOReturnSuccess;
        },this);
        loop->release();release();
    }
    void setFenceIrqWait(bool waiting) {
        if(!fenceIrqLoop)return;
        IOSimpleLock *lock=__atomic_load_n(&gFenceIrqLock,__ATOMIC_ACQUIRE);
        const auto state=IOSimpleLockLockDisableInterrupt(lock);
        gFenceIrqWaiting=waiting;
        IOSimpleLockUnlockEnableInterrupt(lock,state);
    }
    void clearFenceWait() {
        setFenceIrqWait(false);
        fenceFor=nullptr;fenceSince=0;
        if(fenceTimer)fenceTimer->cancelTimeout();
    }
    bool directOn=false,directBoot=true,latchTraceFinalOnly=false;
    static constexpr uint32_t kVig[2]={0x4000,0x6000},kCtlFlush=0x15018,kBootIova=0xb8000000U,kBootStride=0x2fa0;
    uint32_t panelLeftPipe=kVig[0];
    uint32_t panelFlipMask=3;
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
    static constexpr uint32_t kPanelCtl=0x15000,kPanelDma=0x26000;
    static constexpr uint32_t kPanelVigStage=7u,kPanelDmaStage=7u<<21;
    static constexpr uint32_t kPanelVigFetch=1u<<16,kPanelDmaFetch=1u<<1;
    static constexpr uint32_t kPanelDmaFlush=1u<<12;
    static constexpr uint32_t kPanelRouteFlush=3u|kPanelDmaFlush|(1u<<6)|(1u<<7)|(1u<<17);
    static constexpr uint32_t kPanelMixer[]={0x44000,0x45000};
    static constexpr uint32_t kPanelBlendOffsets[]={0x20,0x38,0x50,0x68,0x80,0x98,0xb0,0xc8,0xe0,0xf8,0x110};
    static constexpr uint32_t kPanelSrcOrder=1u<<4;
    static constexpr uint32_t kPanelPipeRegisters[]={0x000,0x008,0x00c,0x010,0x014,0x018,0x01c,0x020,0x024,0x028,
        0x030,0x034,0x038,0x040,0x044,0x048,0x060,0x064,0x06c,0x070,0x074,0x078,0x100,0x104,0x108,
        0x110,0x114,0x118,0x120,0x124,0x128,0x130,0x134,0x150,0x170,0x1bc,0x1f0};
    uint32_t panelStage[2]={},panelFetch=0,panelRightFormatOp=0,panelBlendStage=0;
    uint32_t panelMixerSaved[2][3]={};
    uint32_t panelDmaSaved[sizeof(kPanelPipeRegisters)/sizeof(kPanelPipeRegisters[0])]={};
    IOMemoryMap *panelVbif=nullptr;
    uint32_t panelOt=0,panelMemType=0,panelQos[2][8]={};
    bool panelRouteUncertain=false,panelDpSampled=false;
    unsigned panelRouteFrames=0;

    uint32_t readMdp(uint32_t offset) const {return mdp[offset/4];}
    void writeMdp(uint32_t offset,uint32_t value) {mdp[offset/4]=value;}
    static void fenceMdp() {__asm__ volatile("dsb sy" ::: "memory");}

    bool commitPanelRoute() {
        fenceMdp();
        writeMdp(kCtlFlush,kPanelRouteFlush);
        fenceMdp();
        for(unsigned retry=0;retry<24;++retry) {
            if(!(readMdp(kCtlFlush)&kPanelRouteFlush))return true;
            IOSleep(1);
        }
        return false;
    }

    // Cliffs maps the borrowed DMA1 to XIN5. Carry over the active VIG0
    // client's memory type, outstanding read limit and RT priority.
    bool preparePanelFetch() {
        constexpr uint32_t dmaHalt=1u<<5;
        auto *memory=IODeviceMemory::withRange(0x0aeb0000,0x1000);
        panelVbif=memory?memory->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr;
        OSSafeReleaseNULL(memory);
        if(!panelVbif)return false;
        auto *vbif=reinterpret_cast<volatile uint32_t *>(panelVbif->getVirtualAddress());
        if(vbif[0]!=0x10000000 || (vbif[0x200/4]&dmaHalt)) {
            OSSafeReleaseNULL(panelVbif);return false;
        }
        panelOt=vbif[0xb4/4]&0xff00;
        const uint32_t newOt=(vbif[0xb0/4]&0xff)<<8;
        if(panelOt!=newOt) {
            vbif[0xb4/4]=(vbif[0xb4/4]&~0xff00u)|newOt;
            vbif[0x200/4]|=dmaHalt;
            fenceMdp();
            unsigned retry=0;
            for(;retry<200 && !(vbif[0x204/4]&(dmaHalt<<16));++retry)IODelay(10);
            vbif[0x200/4]&=~dmaHalt;
            if(retry==200) {
                vbif[0xb4/4]=(vbif[0xb4/4]&~0xff00u)|panelOt;
                fenceMdp();OSSafeReleaseNULL(panelVbif);return false;
            }
        }
        constexpr unsigned fields[]={0x550,0x590};
        constexpr uint32_t mask=7u<<20;
        panelMemType=vbif[0x160/4]&mask;
        vbif[0x160/4]=(vbif[0x160/4]&~mask)|((vbif[0x160/4]&7u)<<20);
        for(unsigned table=0;table<2;++table) {
            for(unsigned priority=0;priority<8;++priority) {
                const unsigned index=(fields[table]+8*priority)/4;
                const uint32_t value=vbif[index];
                panelQos[table][priority]=value&mask;
                vbif[index]=(value&~mask)|((value&7u)<<20);
            }
        }
        fenceMdp();
        return true;
    }

    void restorePanelFetch() {
        auto *vbif=reinterpret_cast<volatile uint32_t *>(panelVbif->getVirtualAddress());
        constexpr unsigned fields[]={0x550,0x590};
        constexpr uint32_t mask=7u<<20;
        vbif[0xb4/4]=(vbif[0xb4/4]&~0xff00u)|panelOt;
        vbif[0x160/4]=(vbif[0x160/4]&~mask)|panelMemType;
        for(unsigned table=0;table<2;++table) {
            for(unsigned priority=0;priority<8;++priority) {
                const unsigned index=(fields[table]+8*priority)/4;
                vbif[index]=(vbif[index]&~mask)|panelQos[table][priority];
            }
        }
        fenceMdp();
        OSSafeReleaseNULL(panelVbif);
    }

    void writePanelRoute(bool dma) {
        // OEM _sde_crtc_set_src_split_order treats the spatial order as
        // independent of the SSPP index. DMA1 is left even though its index
        // is higher than VIG1. Both mixers retain the same split stage.
        writeMdp(kVig[1]+0x038,dma?(panelRightFormatOp|kPanelSrcOrder):panelRightFormatOp);
        for(unsigned lm=0;lm<2;++lm) {
            const uint32_t stages=panelStage[lm];
            const uint32_t mixer=kPanelMixer[lm];
            const uint32_t blend=mixer+kPanelBlendOffsets[panelBlendStage-1];
            // OEM setup_color3 and the opaque blend for a single xRGB
            // stage over the border. Keep the mixer split/control bits.
            writeMdp(mixer,dma?((panelMixerSaved[lm][0]&~0xfffu)|(1u<<panelBlendStage)):panelMixerSaved[lm][0]);
            writeMdp(blend,dma?0x100:panelMixerSaved[lm][1]);
            writeMdp(blend+4,dma?0x00ff0000:panelMixerSaved[lm][2]);
            writeMdp(kPanelCtl+lm*4,dma?(stages&~kPanelVigStage)|((stages&kPanelVigStage)<<21):stages);
        }
        writeMdp(kPanelCtl+0xfc,dma?(panelFetch&~kPanelVigFetch)|kPanelDmaFetch:panelFetch);
    }

    // Sample the same latched panel framebuffer on both sides of CTL0's
    // commit while the panel work-loop gate excludes new flips.
    void samplePanelPixels(const char *phase) {
        constexpr uint32_t status=1u<<9, active=1u<<8, clear=1u<<10;
        constexpr uint32_t offsets[]={kPanelMixer[0]+0x310,kPanelMixer[1]+0x310,0x35180,0x36180};
        uint32_t saved[4],codes[4]={};
        unsigned armed=0,valid=0;
        for(unsigned i=0;i<4;++i) {
            saved[i]=readMdp(offsets[i]);
            if(saved[i]&active)continue;
            writeMdp(offsets[i],clear);fenceMdp();
            writeMdp(offsets[i],0x80000101u|(i>=2?(1u<<24):0));
            armed|=1u<<i;
        }
        fenceMdp();
        for(unsigned retry=0;armed && retry<18;++retry) {
            for(unsigned i=0;i<4;++i) {
                if(!(armed&(1u<<i)) || (valid&(1u<<i)) || !(readMdp(offsets[i])&status))continue;
                codes[i]=readMdp(offsets[i]+4);valid|=1u<<i;
            }
            if(valid==armed)break;
            IOSleep(1);
        }
        for(unsigned i=0;i<4;++i) {
            if(armed&(1u<<i))writeMdp(offsets[i],saved[i]&~(status|clear));
        }
        fenceMdp();
        printf("[dp xr10] panel pixels %s valid=%x mixer=%08x/%08x intf=%08x/%08x\n",
               phase,valid,codes[0],codes[1],codes[2],codes[3]);
    }

    bool movePanelLeftToDma() {
        const uint32_t vig=kVig[0],dma=kPanelDma;
        panelFetch=readMdp(kPanelCtl+0xfc);
        panelStage[0]=readMdp(kPanelCtl);panelStage[1]=readMdp(kPanelCtl+4);
        const uint32_t leftExt=readMdp(kPanelCtl+0x40),rightExt=readMdp(kPanelCtl+0x44);
        const uint32_t leftStage=panelStage[0]&kPanelVigStage;
        const uint32_t bothStages=leftStage|(leftStage<<3);
        constexpr uint32_t border=1u<<24;
        panelRightFormatOp=readMdp(kVig[1]+0x038);
        // Both mixers see the source-split stage. Substitute only its left
        // fetch client and preserve the full dual-DSI mixer and DSC state.
        if(readMdp(0)!=0xa0010000 || !(readMdp(0x3526c)&1) || !(readMdp(0x3626c)&1) ||
           panelFetch!=0x30000 || leftStage<2 ||
           (panelStage[0]&~border)!=bothStages || (panelStage[1]&~border)!=bothStages ||
           leftExt || rightExt || (panelRightFormatOp&~kPanelSrcOrder)!=0x80000000 ||
           readMdp(vig)!=0x08580640 || readMdp(vig+0x00c)!=readMdp(vig) || readMdp(vig+0x008) ||
           readMdp(vig+0x030)!=0x000237ff || readMdp(vig+0x034)!=0x03020001 ||
           readMdp(vig+0x038)!=0x80000000 || !readMdp(vig+0x014))return false;
        constexpr uint32_t otherControls[]={0x16000,0x17000,0x18000};
        for(uint32_t ctl:otherControls)
            if(readMdp(ctl+0xfc)&(kPanelVigFetch|kPanelDmaFetch))return false;
        for(unsigned lm=0;lm<4;++lm) {
            if((readMdp(kPanelCtl+0x70+lm*4)&(0xfu<<12)) ||
               (readMdp(kPanelCtl+0xa0+lm*4)&0xfu) ||
               (lm>=2 && (readMdp(kPanelCtl+lm*4)&(kPanelVigStage|kPanelDmaStage))))return false;
        }
        panelBlendStage=leftStage-1;
        for(unsigned lm=0;lm<2;++lm) {
            const uint32_t mixer=kPanelMixer[lm],blend=mixer+kPanelBlendOffsets[panelBlendStage-1];
            panelMixerSaved[lm][0]=readMdp(mixer);
            panelMixerSaved[lm][1]=readMdp(blend);
            panelMixerSaved[lm][2]=readMdp(blend+4);
        }
        if(native_legacy_dp_debug())samplePanelPixels("before DMA1");
        const uint32_t clock=readMdp(dma+0x330);
        writeMdp(dma+0x330,clock|1);
        fenceMdp();
        if(!preparePanelFetch()) {
            writeMdp(dma+0x330,clock);fenceMdp();return false;
        }
        for(unsigned i=0;i<sizeof(panelDmaSaved)/sizeof(panelDmaSaved[0]);++i) {
            const uint32_t offset=kPanelPipeRegisters[i];
            panelDmaSaved[i]=readMdp(dma+offset);
            // The destination is an unused non-secure solo DMA rect. The
            // live panel supplies the remaining linear fetch configuration.
            const uint32_t value=offset==0x170?0:readMdp(vig+offset);
            writeMdp(dma+offset,offset==0x070?value&~0xfu:value);
        }
        writePanelRoute(true);
        if(!commitPanelRoute()) {
            writePanelRoute(false);
            if(commitPanelRoute()) {
                for(unsigned i=0;i<sizeof(panelDmaSaved)/sizeof(panelDmaSaved[0]);++i)
                    writeMdp(dma+kPanelPipeRegisters[i],panelDmaSaved[i]);
                restorePanelFetch();
            } else panelRouteUncertain=true;
            writeMdp(dma+0x330,clock);fenceMdp();
            return false;
        }
        panelLeftPipe=dma;panelFlipMask=kPanelDmaFlush|2;
        panelRouteFrames=0;panelDpSampled=false;
        writeMdp(dma+0x330,clock);fenceMdp();
        if(native_legacy_dp_debug()) {
            samplePanelRoute("DMA1");
            samplePanelPixels("after DMA1");
        }
        return true;
    }

    bool restorePanelLeftToVig() {
        const uint32_t vig=kVig[0],dma=kPanelDma;
        if(panelLeftPipe!=dma)return true;
        if((readMdp(kPanelCtl+0xfc)&(kPanelVigFetch|kPanelDmaFetch))!=kPanelDmaFetch ||
           (readMdp(0x170fc)&kPanelVigFetch))return false;
        const uint32_t clock=readMdp(vig+0x330);
        writeMdp(vig+0x330,clock|1);
        writeMdp(vig+0x014,readMdp(dma+0x014));
        writeMdp(vig+0x024,readMdp(dma+0x024));
        writePanelRoute(false);
        if(!commitPanelRoute()) {
            writePanelRoute(true);
            if(!commitPanelRoute())panelRouteUncertain=true;
            writeMdp(vig+0x330,clock);fenceMdp();
            return false;
        }
        writeMdp(vig+0x330,clock);fenceMdp();
        panelLeftPipe=vig;panelFlipMask=3;
        const uint32_t dmaClock=readMdp(dma+0x330);
        writeMdp(dma+0x330,dmaClock|1);fenceMdp();
        for(unsigned i=0;i<sizeof(panelDmaSaved)/sizeof(panelDmaSaved[0]);++i)
            writeMdp(dma+kPanelPipeRegisters[i],panelDmaSaved[i]);
        restorePanelFetch();
        writeMdp(dma+0x330,dmaClock);fenceMdp();
        if(native_legacy_dp_debug())samplePanelRoute("VIG0");
        return true;
    }

    void samplePanelRoute(const char *state) {
        const uint32_t left=panelLeftPipe,right=kVig[1];
        printf("[dp xr10] panel %s stage=%08x/%08x fetch=%08x flush=%08x "
               "left=%08x/%08x right=%08x/%08x sspp=%08x/%08x mixer=%08x/%08x clk=%x/%x cdp=%x/%x "
               "uidle=%x/%x frames=%u/%u\n",
               state,readMdp(kPanelCtl),readMdp(kPanelCtl+4),readMdp(kPanelCtl+0xfc),readMdp(kCtlFlush),
               readMdp(left+0x14),readMdp(left+0xa4),readMdp(right+0x14),readMdp(right+0xa4),
               readMdp(left+0x38),readMdp(right+0x38),readMdp(kPanelMixer[0]),readMdp(kPanelMixer[1]),
               readMdp(left+0x334),readMdp(right+0x334),readMdp(left+0x134),readMdp(right+0x134),
               readMdp(left+0x1f0),readMdp(right+0x1f0),readMdp(0x350ac),readMdp(0x360ac));
    }
#endif

    void startDirect() {
        unsigned mode=0;PE_parse_boot_argn("dpu-scanout",&mode,sizeof(mode));
        if(mode<2 || !&native_ufs_dpu_map || !&native_ufs_dpu_state || !(native_ufs_dpu_state>>31) || !primary)return;
        IODeviceMemory *memory=IODeviceMemory::withRange(0xae01000,0x8f000);
        mdpMap=memory?memory->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr;
        if(memory)memory->release();
        directPages=static_cast<uint64_t *>(IOMallocData(8192*sizeof(uint64_t)));
        IOWorkLoop *loop=getWorkLoop();
        latchTimer=loop?IOTimerEventSource::timerEventSource(this,&NativeLegacyDisplay::latchFired):nullptr;
        fenceTimer=loop?IOTimerEventSource::timerEventSource(this,&NativeLegacyDisplay::fenceFired):nullptr;
        if(!mdpMap || !directPages || !latchTimer || !fenceTimer || loop->addEventSource(fenceTimer)!=kIOReturnSuccess || loop->addEventSource(latchTimer)!=kIOReturnSuccess) {
            OSSafeReleaseNULL(mdpMap);OSSafeReleaseNULL(latchTimer);OSSafeReleaseNULL(fenceTimer);
            if(directPages){IOFreeData(directPages,8192*sizeof(uint64_t));directPages=nullptr;}
            return;
        }
        mdp=reinterpret_cast<volatile uint32_t *>(mdpMap->getVirtualAddress());

        unsigned diag=0;PE_parse_boot_argn("sheng-diag",&diag,sizeof(diag));
        latchTraceFinalOnly=diag==2;
        directOn=true;gDirectDisplay=this;
        startFenceIrq(loop);
    }
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
    friend IOReturn native_legacy_panel_route_dma(bool);
    IOReturn routePanelDma(bool dma) {
        if(!directOn || panelRouteUncertain)return kIOReturnNotReady;
        if((panelLeftPipe==kPanelDma)==dma)return kIOReturnSuccess;
        if(latchRequest || readMdp(kCtlFlush))return kIOReturnBusy;
        const bool routed=dma?movePanelLeftToDma():restorePanelLeftToVig();
        __atomic_store_n(&gPanelDmaLeftReady,routed && dma,__ATOMIC_RELEASE);
        if(!routed)printf("[dp xr10] panel route failed dma=%u uncertain=%u\n",unsigned(dma),unsigned(panelRouteUncertain));
        return routed?kIOReturnSuccess:kIOReturnIOError;
    }
#endif
    // The diagnostic screenshot reads the boot memory, which the display no longer scans: draw the surface on screen into it (rows of the
    // visible width) so the picture shows what the panel shows.
    friend void native_legacy_direct_snapshot(void);
    void snapshot() {
        if(!directOn || directBoot || shownSlot<0 || !bootMapping || !shownStride)return;
        IOMemoryDescriptor *source=directSlots[shownSlot].memory;
        PE_Video video={};uint32_t width=0,height=0;getDisplayDimensions(&width,&height);
        if(!source || PE_current_console(&video) || video.v_baseAddr!=bootMapping->getPhysicalAddress() || video.v_width!=width || video.v_height!=height)return;
        uint8_t *out=reinterpret_cast<uint8_t *>(bootMapping->getVirtualAddress());
        for(uint32_t y=0;y<height && uint64_t(y+1)*video.v_rowBytes<=bootMapping->getLength();++y)
            if(source->readBytes(uint64_t(y)*shownStride,out+uint64_t(y)*video.v_rowBytes,uint64_t(width)*4)!=uint64_t(width)*4)return;
    }
    void flip(uint32_t iova,uint32_t stride) {
        shownStride=stride;
        const uint32_t pipes[]={panelLeftPipe,kVig[1]};
        for(uint32_t pipe:pipes){mdp[(pipe+0x14)/4]=iova;mdp[(pipe+0x24)/4]=stride&0xffff;}
        __asm__ volatile("dsb sy" ::: "memory");
        mdp[kCtlFlush/4]=panelFlipMask;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    // The slot that holds this surface, mapping it into a free one (never the one on screen or the one waiting to latch) the first time.
    int directSlot(OSObject *surface,IOMemoryDescriptor *memory) {
        ++directClock;
        int pick=-1;
        for(unsigned k=0;k<kDirectSlots;++k)if(directSlots[k].surface==surface && directSlots[k].memory==memory){directSlots[k].used=directClock;return int(k);}
        for(unsigned k=0;k<kDirectSlots;++k) {
            if(int(k)==shownSlot || int(k)==pendingSlot)continue;
            if(pick<0 || !directSlots[k].surface || (directSlots[pick].surface && directSlots[k].used<directSlots[pick].used))pick=int(k);
        }
        if(pick<0)return -1;
        DirectSlot &slot=directSlots[pick];
        if(slot.surface) {
            slot.memory->complete();OSSafeReleaseNULL(slot.memory);OSSafeReleaseNULL(slot.surface);
            native_legacy_direct[6]=native_legacy_direct[6]+1;
        }
        const unsigned count=native_dpu_wire_pages(memory,directPages,8192);
        const uint32_t iova=count?native_ufs_dpu_map(unsigned(pick),directPages,count):0;
        if(!iova){if(count)memory->complete();native_legacy_direct[2]=native_legacy_direct[2]+1;return -1;}
        surface->retain();memory->retain();
        slot={surface,memory,iova,directClock,directPages[0]};
        native_legacy_direct[1]=native_legacy_direct[1]+1;
        return pick;
    }
    // A provider's failed query is not completion. Retry on a fence IRQ or
    // timer without blocking the display work loop.
    bool traceGpuComplete=false;
    bool gpuWrote(const OriginalLegacySwapRequest *request) {
        traceGpuComplete=false;
        if(fenceFor!=request) {
            fenceFor=request;fenceTarget=0;fenceSince=0;fenceCaptured=false;fenceSlow=false;
            setFenceIrqWait(true);
        }
        uint32_t submitted=0,retired=0,detail[3]={0,0,4};
        // Preserve the CPU-only backend when no GPU fence interface is linked.
        if(!&native_adreno_scanout_fences_detail && !&native_adreno_fences_detail && !&native_adreno_fences) {
            gpuTraceEvent(GpuTraceDisplayFence,0,traceId(request),0,0,0,0,0,0,0,4);
            clearFenceWait();return true;
        }
        bool known=false,exact=false,exactComplete=false;
#if defined(NATIVE_LEGACY_SURFACE_ID)
        if(&native_adreno_poll_scanout_fence)for(unsigned i=0;i<8;++i) {
            auto &producer=swapFences[i];
            if(validated[i]!=request || !producer.fence)continue;
            const unsigned status=native_adreno_poll_scanout_fence(&producer);
            if(!status) {
                producer={};fenceCaptured=false;
                break;
            }
            exact=known=true;
            exactComplete=status==2;
            submitted=producer.fence;
            detail[2]=6;
            break;
        }
#endif
        if(!exact && &native_adreno_scanout_fences_detail)
            known=native_adreno_scanout_fences_detail(&submitted,&retired,detail,fenceCaptured?&fenceTarget:nullptr);
        else if(!exact && &native_adreno_fences_detail)
            known=native_adreno_fences_detail(&submitted,&retired,detail);
        else if(!exact)known=native_adreno_fences(&submitted,&retired);
        if(known && !fenceCaptured) {
            fenceTarget=submitted;fenceCaptured=true;
        }
        if(known && (exact?exactComplete:int32_t(retired-fenceTarget)>=0)) {
            traceGpuComplete=true;
            if(exact)gpuTraceEvent(GpuTraceScanoutReady,0,traceId(request),fenceTarget);
            gpuTraceEvent(GpuTraceDisplayFence,0,traceId(request),1,fenceTarget,submitted,retired,0,detail[0],detail[1],detail[2]);
            if(fenceSince)note(3,-1,request);
            if(fenceSince) {
                uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time()-fenceSince,&ns);
                const uint32_t us=uint32_t(ns/1000);
                native_legacy_direct[10]=native_legacy_direct[10]+us;
                if(us>native_legacy_direct[11])native_legacy_direct[11]=us;
                if(us>=8000)native_legacy_direct[13]=native_legacy_direct[13]+1;
            }
            clearFenceWait();return true;
        }
        if(!fenceSince) {fenceSince=mach_absolute_time();native_legacy_direct[9]=native_legacy_direct[9]+1;stat(6);note(2,-1,request);}
        uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time()-fenceSince,&ns);
        if(ns>=250000000ull && !fenceSlow) {
            gpuTraceEvent(GpuTraceDisplayFence,0,traceId(request),2,fenceTarget,submitted,retired,ns,detail[0],detail[1],detail[2]);
            native_legacy_direct[12]=native_legacy_direct[12]+1;
            fenceSlow=true;
        }
        // Detail 5 means a display-dependent switch was triggered. This
        // remains a pending fence, with its own uncoalesced trace event.
        const unsigned reason=!known?4:detail[2]==5?5:3;
        gpuTraceEvent(GpuTraceDisplayFence,0,traceId(request),reason,fenceTarget,submitted,retired,ns,detail[0],detail[1],detail[2]);
        // Only a delivered retry qualifies the longer fallback.
        const bool irqLive=fenceIrqLoop && __atomic_load_n(&native_legacy_fence_irq_stats[2],__ATOMIC_RELAXED);
        fenceTimer->setTimeoutUS(irqLive?500:200);
        return false;
    }
    static void fenceFired(OSObject *owner,IOTimerEventSource *) {static_cast<NativeLegacyDisplay *>(owner)->fenceTick(false);}
    void fenceTick(bool irq) {
        // A queued wake can outlive cancellation or race the other wake
        // source. Only a waiting fence may release the transfer gate.
        if(!fenceSince || !transferred || latchRequest || gpuRequest || (irq && !fenceFor))return;
        __atomic_fetch_add(&native_legacy_fence_irq_stats[irq?2:3],1,__ATOMIC_RELAXED);
        transferred=false;kickSwapQueue();
        if(!transferred)clearFenceWait();
    }
    static void latchFired(OSObject *owner,IOTimerEventSource *) {static_cast<NativeLegacyDisplay *>(owner)->latchTick();}
    void latchTick() {
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
        if(external){pollExternal();return;}
#endif
        if(!latchRequest)return;
        uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time()-latchStart,&ns);
        const uint32_t flush=mdp[kCtlFlush/4];
        const bool waiting=(flush&panelFlipMask) && ns<50000000ull;
        if(!latchTraceFinalOnly || !waiting)
            gpuTraceEvent(GpuTraceDisplayLatch,0,traceId(latchRequest),flush,ns,shownSlot,pendingSlot);
        if(waiting){latchTimer->setTimeoutUS(500);return;}
        if(ns>=50000000ull)native_legacy_direct[3]=native_legacy_direct[3]+1;
        const uint32_t us=uint32_t(ns/1000);
        if(us>native_legacy_direct[4])native_legacy_direct[4]=us;
        native_legacy_direct[5]=native_legacy_direct[5]+us;
        // A negative pending slot is the pre-filled GOP buffer. Keep the old
        // direct slot pinned until the DPU has latched that buffer.
        const bool blank = pendingSlot < 0;
        const bool latched = !(flush & panelFlipMask);
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
        if(panelLeftPipe==kPanelDma) {
            if(!latched && native_legacy_direct[3]<=3)samplePanelRoute("panel timeout");
            if(native_legacy_dp_debug()) {
                if(latched && panelRouteFrames<3) {
                    ++panelRouteFrames;
                    samplePanelRoute("panel flip");
                }
                if(latched && !panelDpSampled && (readMdp(0x3426c)&1) && (readMdp(0x170fc)&kPanelVigFetch)) {
                    panelDpSampled=true;
                    samplePanelPixels("DP running");
                }
            }
        }
#endif
        if (!blank || latched) shownSlot = pendingSlot;
        if (blank && latched) {
            directBoot = true;
            native_legacy_direct[8] = native_legacy_direct[8] + 1;
        }
        pendingSlot=-1;
        stat(10);note(5,shownSlot,latchRequest);
        const OriginalLegacySwapRequest *request=latchRequest;latchRequest=nullptr;
        if (blank) printf("UKE DISP blank: latch_us=%u committed=%u\n", us, (unsigned)latched);
        finishTransfer(request,!blank);
    }
    // Back to the boot loader's memory (the blank frame and the copy are drawn there).
    void directToBoot() {
        if(!directOn || directBoot)return;
        flip(kBootIova,kBootStride);directBoot=true;shownSlot=-1;
        native_legacy_direct[8]=native_legacy_direct[8]+1;
    }
    bool vsyncWanted() const {
        const void *head=nullptr;memcpy(&head,reinterpret_cast<const unsigned char *>(this)+kLegacyVsyncClients,sizeof(head));return head;
    }
    // Selector 72's registration of a vsync client ends in kickSwapQueue (slot 290), which arms the tick; the tick stops by itself once
    // the last client is removed.
    void armVsync() {
        if(!vsyncTimer || vsyncArmed || !vsyncWanted())return;
        vsyncArmed=true;vsyncNext=mach_absolute_time()+vsyncInterval;
        vsyncTimer->wakeAtTime(vsyncNext);native_legacy_vsync_observed(0,vsyncHz);
    }
    static void vsyncFired(OSObject *owner,IOTimerEventSource *) {static_cast<NativeLegacyDisplay *>(owner)->vsyncTick();}
    void vsyncTick() {
        vsyncArmed=false;
        if(!vsyncTimer)return;
        if(!vsyncWanted()){native_legacy_vsync_observed(2,vsyncHz);return;}
        const uint64_t now=mach_absolute_time();
        native_legacy_vsync_notify(this,now,mach_continuous_time(),vsyncInterval);
        native_legacy_vsync_observed(1,vsyncHz);
        vsyncNext+=vsyncInterval;
        if(vsyncNext<=now){vsyncNext=now+vsyncInterval;native_legacy_vsync_observed(3,vsyncHz);}
        vsyncArmed=true;vsyncTimer->wakeAtTime(vsyncNext);
    }
    void startVsync() {
        unsigned hz=native_legacy_refresh_hz();
        bool scanout=primary && bootMapping;
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
        if(external){scanout=externalAccepting;hz=externalRefresh();}
#endif
        if(!hz || hz>240 || !scanout || vsyncTimer)return;
        IOWorkLoop *loop=getWorkLoop();
        if(!loop)return;
        IOTimerEventSource *timer=IOTimerEventSource::timerEventSource(this,&NativeLegacyDisplay::vsyncFired);
        if(!timer)return;
        if(loop->addEventSource(timer)!=kIOReturnSuccess){timer->release();return;}
        nanoseconds_to_absolutetime(1000000000ull/hz,&vsyncInterval);
        vsyncHz=hz;vsyncTimer=timer;native_legacy_vsync_observed(4,hz);
        // A client may already have registered: arm under the gate, like the registration does.
        loop->runAction([](OSObject *owner,void *,void *,void *,void *)->IOReturn {
            static_cast<NativeLegacyDisplay *>(owner)->armVsync();return kIOReturnSuccess;
        },this);
    }
    void stopVsync() {
        if(!vsyncTimer)return;
        vsyncTimer->cancelTimeout();
        if(IOWorkLoop *loop=getWorkLoop())loop->removeEventSource(vsyncTimer);
        OSSafeReleaseNULL(vsyncTimer);vsyncArmed=false;
    }
public:
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
    IOReturn startExternal(IOService *provider) {
        external=true;
        // 24A446 reads a CFBoolean from the framebuffer service and
        // a four-byte CFData index from its provider under the same key.
        auto *identity=OSDynamicCast(OSData,provider->getProperty("external"));
        if(!identity || identity->getLength()!=sizeof(uint32_t) || !setProperty("external",kOSBooleanTrue) ||
           !publishExternalCapabilities() ||
           !setProperty("IOMFBDisplayConnected",false) || !attach(provider))return kIOReturnNoResources;
        if(!startDisplay(provider)){detach(provider);return kIOReturnNotReady;}
        auto *loop=getWorkLoop();
        fenceTimer=loop?IOTimerEventSource::timerEventSource(this,&NativeLegacyDisplay::fenceFired):nullptr;
        latchTimer=loop?IOTimerEventSource::timerEventSource(this,&NativeLegacyDisplay::latchFired):nullptr;
        externalCopyCall=thread_call_allocate_with_options(&NativeLegacyDisplay::externalCopyWorker,this,
                                                           THREAD_CALL_PRIORITY_KERNEL,THREAD_CALL_OPTIONS_ONCE);
        if(!fenceTimer || !latchTimer || !externalCopyCall || loop->addEventSource(fenceTimer)!=kIOReturnSuccess ||
           loop->addEventSource(latchTimer)!=kIOReturnSuccess) {
            stop(provider);
            detach(provider);
            return kIOReturnNoResources;
        }
        return kIOReturnSuccess;
    }

    void registerExternal() {
        IOService::registerService();
        if(native_legacy_dp_debug())printf("[dp desktop] connector registered id=%u state=disconnected registry=%llx\n",
               kExternalFramebufferID,getRegistryEntryID());
    }

    IOReturn setExternalLink(const NativeExternalDisplayLink *link) {
        auto *loop=getWorkLoop();
        if(!loop)return kIOReturnNotReady;
        return loop->runAction([](OSObject *owner,void *arg,void *,void *,void *)->IOReturn {
            return static_cast<NativeLegacyDisplay *>(owner)->updateExternal(static_cast<NativeExternalDisplayLink *>(arg));
        },this,const_cast<NativeExternalDisplayLink *>(link));
    }

    uint32_t getFramebufferID() override {
        return external?kExternalFramebufferID:0x11;
    }

    IOReturn readExternalMode(void *,uint32_t block,uint32_t offset,const uint64_t *,
                              uint32_t inputWords,void *output,uint32_t outputBytes) override {
        // 24A446 IOMobileFramebufferGetDigitalOutMode reads timing and
        // color IDs at bytes 4 and 8 of GetBlock(0x41)'s 44-byte result.
        if(!external || block!=0x41)return kIOReturnUnsupported;
        if(offset || inputWords || !output || outputBytes!=44)return kIOReturnBadArgument;
        auto *loop=getWorkLoop();
        if(!loop)return kIOReturnNotReady;
        return loop->runAction([](OSObject *owner,void *arg,void *,void *,void *)->IOReturn {
            if(!static_cast<NativeLegacyDisplay *>(owner)->externalAccepting)return kIOReturnNotReady;
            const uint32_t words[11]={0,kDisplayTimingID,kDisplayColorID};
            memcpy(arg,words,sizeof(words));
            return kIOReturnSuccess;
        },this,output);
    }

    IOReturn setDisplayMode(uint32_t colorID,uint32_t timingID) override {
        if(!external)return kIOReturnUnsupported;
        // Selector 23 passes the color element first and the timing
        // element second, as in setDigitalOutMode on macOS.
        struct ModeSelection {uint32_t colorID,timingID;};
        ModeSelection mode={colorID,timingID};
        auto *loop=getWorkLoop();
        if(!loop)return kIOReturnNotReady;
        return loop->runAction([](OSObject *owner,void *arg,void *,void *,void *)->IOReturn {
            const auto &mode=*static_cast<const ModeSelection *>(arg);
            auto *display=static_cast<NativeLegacyDisplay *>(owner);
            const bool ready=display->externalAccepting;
            const bool supported=mode.colorID==kDisplayColorID && mode.timingID==kDisplayTimingID;
            if(!ready || !supported || native_legacy_dp_debug())printf("[dp desktop] set mode timing=%u color=%u ready=%u supported=%u\n",
                   mode.timingID,mode.colorID,ready,supported);
            if(!ready)return kIOReturnNotReady;
            if(!supported)return kIOReturnUnsupported;
            return display->setProperty("DPTimingModeId",mode.timingID,32)?kIOReturnSuccess:kIOReturnNoResources;
        },this,&mode);
    }
#endif
    // Called by the GPU client's completion (any thread): the swap is finished on the framebuffer's work loop.
    void gpuComplete(int status) {
        struct Args {NativeLegacyDisplay *display;int status;} args={this,status};
        IOWorkLoop *loop=getWorkLoop();
        auto action=[](OSObject *,void *a0,void *,void *,void *)->IOReturn {
            Args *a=static_cast<Args *>(a0);a->display->finishGpuSwap(a->status);return kIOReturnSuccess;
        };
        if(loop)loop->runAction(action,this,&args);else finishGpuSwap(status);
    }
    void free() override {stopVsync();if(logicalPM){PMstop();logicalPM=false;}primary=false;OSSafeReleaseNULL(bootMapping);IOMobileFramebufferLegacy::free();}
    void stop(IOService *provider) override {
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
        if(external) {
            externalAccepting=false;
            drainExternalCopy();
            if(externalCopyCall){thread_call_free(externalCopyCall);externalCopyCall=nullptr;}
        }
#endif
        stopFenceIrq();stopVsync();
        transferred=false;for(auto &entry: validated)entry=nullptr;gpuRequest=nullptr;gpuRetired=false;
        directToBoot();latchRequest=nullptr;fenceFor=nullptr;fenceSince=0;pendingSlot=-1;
        if(fenceTimer){fenceTimer->cancelTimeout();if(IOWorkLoop *loop=getWorkLoop())loop->removeEventSource(fenceTimer);OSSafeReleaseNULL(fenceTimer);}
        if(latchTimer){latchTimer->cancelTimeout();if(IOWorkLoop *loop=getWorkLoop())loop->removeEventSource(latchTimer);OSSafeReleaseNULL(latchTimer);}
        directOn=false;
        if(logicalPM){PMstop();logicalPM=false;}
        primary=false;IOMobileFramebufferLegacy::stop(provider);OSSafeReleaseNULL(bootMapping);
    }
    // The panel is already lit by the firmware's GOP framebuffer, which is the one thing the original code's power-state word (the "powered" word
    // of the state pair) is meant to say; the platform subclass that normally writes it is not part of this
    // port, so without it the user client's wait (selector 6) answers kIOReturnBusy forever and the compositor never presents. This is the
    // original state setter (the virtual the original code calls with this same request shape) with only the powered word named.
    void announcePoweredByFirmware() {
        OriginalLegacyStateRequest request={1,0,0,1,1,{}};
#if defined(NATIVE_LEGACY_BOOT_SCANOUT_REQUESTED) && NATIVE_LEGACY_BOOT_SCANOUT_REQUESTED
        // The qualified 24A446 family also gates swap submission on its
        // requested state. The primary GOP mapping is already validated and
        // usable here: publish that initial logical scanout request through
        // the original setter, alongside the firmware-powered state. This
        // does not implement a panel power transition or change IPC results.
        request.skipRequested=0;
        request.requested=1;
#endif
        applyStateRequest(&request,false);
    }
    bool start(IOService *provider) override {
        if(!startDisplay(provider))return false;
        publishOneLayer();
        startVsync();startDirect();return true;
    }
    // CoreAnimation reads how many layers the display scans out from IOMFBNumLayers (MaxNumLayers). Without the property it may hand a
    // full-screen layer (an app's Metal layer) to the display as a detached layer of its own, copied through the IOSurfaceAccelerator
    // scaler, which does not exist here (backboardd aborts: "Failed to create IOSurfaceAccelerator"). This display scans out one layer.
    bool publishOneLayer(bool fullFrame=false) {
        OSDictionary *layers=OSDictionary::withCapacity(fullFrame?2:1);
        OSNumber *count=OSNumber::withNumber(1ULL,32);
        OSNumber *required=fullFrame?OSNumber::withNumber(1ULL,32):nullptr;
        // A full assembled frame is requested for paths that need one. Native
        // damage still supplies a complete surface through preserved pixels.
        const bool ok=layers && count && layers->setObject("MaxNumLayers",count) &&
            (!fullFrame || (required && layers->setObject("FullFrameRequired",required))) &&
            setProperty("IOMFBNumLayers",layers);
        OSSafeReleaseNULL(required);
        OSSafeReleaseNULL(count);OSSafeReleaseNULL(layers);
        return ok;
    }
    bool startDisplay(IOService *provider) {
        if(!IOMobileFramebufferLegacy::start(provider))return false;
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
        if(external)return true;
#endif
        if(!native_legacy_ring) {
            const uint32_t cap=65536;
            volatile uint64_t (*memory)[2]=(volatile uint64_t (*)[2])IOMallocZero(sizeof(uint64_t)*2*cap);
            if(memory) {native_legacy_ring=memory;native_legacy_ring_cap=cap;}
        }
        if(primary && bootMapping)announcePoweredByFirmware();
        unsigned enabled=0;PE_parse_boot_argn("offline-legacy-pm",&enabled,sizeof(enabled));
        if(!enabled)return true;
        unsigned phase=0;PE_parse_boot_argn("offline-legacy-phase",&phase,sizeof(phase));
        if(enabled!=1 || phase!=4 || !provider || !bootMapping || !primary) {
            native_legacy_pm_observed(1,kIOReturnNotReady,0);IOMobileFramebufferLegacy::stop(provider);return false;
        }
        // Actual IOKit PM lifecycle for logical scanout scheduling only. GOP
        // provides no panel power switch: neither state advertises physical
        // power output, power control or a hardware power transition.
        static IOPMPowerState states[2]={};
        states[0].version=states[1].version=1;
        states[1].capabilityFlags=kIOPMDeviceUsable;
        PMinit();logicalPM=initialized;
        if(!logicalPM){native_legacy_pm_observed(1,kIOReturnNotReady,0);IOMobileFramebufferLegacy::stop(provider);return false;}
        provider->joinPMtree(this);
        IOReturn status=registerPowerDriver(this,states,2);native_legacy_pm_observed(1,status,0);
        if(status==kIOReturnSuccess){status=changePowerStateToPriv(1);native_legacy_pm_observed(2,status,1);}
        if(status!=kIOReturnSuccess){PMstop();logicalPM=false;IOMobileFramebufferLegacy::stop(provider);return false;}
        return true;
    }
    IOReturn setPowerState(unsigned long ordinal,IOService *device) override {
        if(!logicalPM)return IOMobileFramebufferLegacy::setPowerState(ordinal,device);
        if(ordinal>1 || !bootMapping){native_legacy_pm_observed(3,kIOReturnUnsupported,ordinal);return kIOReturnUnsupported;}
        native_legacy_pm_observed(3,kIOReturnSuccess,ordinal);
        IOReturn status=IOMobileFramebufferLegacy::setPowerState(ordinal,device);
        native_legacy_pm_observed(4,status,ordinal);return status;
    }
    // The explicit offline system-client experiment publishes only the real
    // GOP mode. Unknown backend calls retain their stop-with-caller guards.
    void registerService(IOOptionBits options=0) override {
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
        if(external)return; // startExternal publishes after installing its fence source.
#endif
        unsigned enabled=0;PE_parse_boot_argn("offline-legacy-register",&enabled,sizeof(enabled));
        if(enabled!=1)native_legacy_backend_guard(84,this,__builtin_return_address(0));
        // Nothing in the family publishes IOMFBDisplayRefresh (its platform subclass does), and without it the render server keeps its own
        // 1/60 s heartbeat (int-210: refresh=0). Publish it before any client can find the display, only when vsync asks for more.
        unsigned hz=native_legacy_refresh_hz();
        if(primary && hz>60 && hz<=240)native_legacy_set_refresh_properties(this);
        IOService::registerService(options);native_legacy_registration_observed(this);
    }
    bool isMainDisplay() override {return primary;}
    // The render server paces its display timer by the minimum refresh interval in IOMFBDisplayRefresh (int-209: no vsync client ever
    // registered, frames came every 16.7 ms), and the generic slot 301 fixes it at 1/60 s. With vsync=<Hz> it reports the panel's
    // own rate instead; the maximum interval and the step keep the original values. Words in 32.32 seconds, then their mach times.
    // The original maximum interval is 1/24 s (int-240), which offers the render server a 24 to vsync Hz range. The panel has no
    // variable refresh, so vsync-fixed=1 reports the maximum interval equal to the minimum: one fixed rate.
    bool getRefreshAttributes(uint64_t *words,bool fixed) override {
        if(!IOMobileFramebufferLegacy::getRefreshAttributes(words,fixed) || !words)return false;
        unsigned hz=native_legacy_refresh_hz();
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
        if(external) {
            hz=externalRefresh();
            if(!hz)return false;
            const uint64_t interval=(1ull<<32)/hz;
            uint64_t ticks=0;nanoseconds_to_absolutetime(interval*1000000000ull>>32,&ticks);
            words[0]=words[2]=interval;words[1]=words[3]=ticks;
            return true;
        }
#endif
        if(hz<=60 || hz>240)return true;
        unsigned locked=0;PE_parse_boot_argn("vsync-fixed",&locked,sizeof(locked));
        const uint64_t interval=(1ull<<32)/hz;
        uint64_t machTime=0;nanoseconds_to_absolutetime(interval*1000000000ull>>32,&machTime);
        words[0]=interval;words[1]=machTime;
        if(fixed || locked==1){words[2]=interval;words[3]=machTime;}
        native_legacy_vsync_observed(5,hz);
        return true;
    }
    // A swap the client submitted while the previous one was still on its way (transferred) is not kicked by the family again: without the
    // re-kick after each retirement it waited for the next submission (int-143: every offer came one frame late, a still screen showed the
    // previous frame until the user touched it again). A retirement inside a kick only asks the running kick to loop.
    bool kicking=false,rekick=false;
    void kickSwapQueue() override {
        armVsync();
        if(kicking){rekick=true;return;}
        kicking=true;
        do {
            rekick=false;
            kickOnce();
            gpuBypass=false;
        } while(rekick && !transferred);
        kicking=false;
    }
    void kickOnce() {
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
        if(external){kickExternal();return;}
#endif
        unsigned enabled=0;PE_parse_boot_argn("offline-legacy-transfer",&enabled,sizeof(enabled));
        stat(1);
        if(enabled!=1 || !logicalPM || !bootMapping || !primary){stat(3);return;}
        if(transferred){stat(2);return;}
        const OriginalLegacySwapRequest *request=pendingSwapRequest();
        if(!request || !isValidated(request)){stat(4);return;}
        // A retry of the same validated direct swap only needs fence progress
        // while it is pending. Recheck the surface and scanout after it signals.
        const bool fenceRetry=directOn && !gpuBypass && !latchRequest && fenceFor==request && fenceSince;
        if(fenceRetry && !gpuWrote(request)) {transferred=true;return;}
        // This bounded first-frame transfer preserves the original queue's
        // resource ownership. Separately gated retirement follows the copy;
        // neither path signals a hardware fence, announces a vblank or
        // claims general producer synchronization.
        // The owned GPU instrument completes its work before submission.
        // The separate original software-renderer experiment uses completed
        // synchronous CPU surfaces, with no GPU or display fence fabricated.
        OSObject *surface=nullptr;
        memcpy(&surface,reinterpret_cast<const unsigned char *>(request)+kRequestSurfaces,sizeof(surface));
        if(!surface) {
            // Validated blank swap (all layers disabled over black): solid-fill the actual GOP.
            PE_Video blank={};
            uint32_t bw=0,bh=0;getDisplayDimensions(&bw,&bh);
            uint64_t blankLength=(uint64_t)bw*bh*4;
            if(PE_current_console(&blank) || blank.v_baseAddr!=bootMapping->getPhysicalAddress() ||
               blank.v_width!=bw || blank.v_height!=bh || blank.v_depth!=32 || blank.v_rotate ||
               !native_legacy_surface_bounds(bw,bh,blank.v_rowBytes,bootMapping->getLength(),bootMapping->getLength())) {
                native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;
            }
            if(!native_legacy_prepare_scanout()) {native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}
            // While the DPU still scans the current direct surface, prepare
            // every pixel of the black GOP frame before exposing it.
            const bool flipToBlank = directOn && !directBoot;
            const uint64_t fillStart = nowUs();
            if(!native_legacy_fill_pixels(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),
                bootMapping->getLength(),blank.v_rowBytes,bw,bh,0xff000000U)) {
                native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
            }
            __asm__ volatile("dsb sy" ::: "memory");
            shadowValid=false;
            transferred=true;
            native_legacy_frame_observed(1,0,0,0,0,0);
            stat(8);note(8,-1,request);
            {const uint32_t colors[4]={0xff000000U,0,0,0};const uint64_t counts[4]={(uint64_t)bw*bh,0,0,0};native_legacy_frame_colors_observed(colors,counts,0);}
            native_legacy_transfer_observed(kIOReturnSuccess,request,blankLength);
            printf("UKE DISP blank: fill_us=%llu flip=%u\n", nowUs()-fillStart, (unsigned)flipToBlank);
            if (flipToBlank) {
                flip(kBootIova,kBootStride);
                pendingSlot = -1;
                latchRequest = request;
                latchStart = mach_absolute_time();
                latchTimer->setTimeoutUS(500);
                return;
            }
            finishTransfer(request);
            return;
        }
        if(!surface->metaCast("IOSurface"))return;
        IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);
        PE_Video video={};
        uint32_t width=0,height=0;getDisplayDimensions(&width,&height);
        uint64_t length=(uint64_t)width*height*4;
        uint64_t sourceStride=native_legacy_surface_stride(surface);
        uint64_t allocation=native_legacy_surface_allocation(surface);
        if(!memory || !memory->metaCast("IOMemoryDescriptor") || !native_legacy_surface_bounds(width,height,sourceStride,allocation,memory->getLength()) ||
           native_legacy_surface_width(surface)<width || native_legacy_surface_height(surface)<height ||
           !nativeScanoutFormat(native_legacy_surface_format(surface),native_legacy_surface_planes(surface)) ||
           PE_current_console(&video) || video.v_baseAddr!=bootMapping->getPhysicalAddress() ||
           video.v_width!=width || video.v_height!=height || video.v_depth!=32 || video.v_rotate ||
           !native_legacy_surface_bounds(width,height,video.v_rowBytes,bootMapping->getLength(),bootMapping->getLength())) {
            native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;
        }
        // The diagnostic renderer repaints the page over the scanout until it is told the system owns the display; the GPU path needs that as much
        // as the CPU copy (int-093: accepted swaps were GPU-copied under a page that kept drawing).
        if(!gpuBypass) {
            if(!native_legacy_prepare_scanout()) {native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}
        }
        noteSurface(surface,memory);
        const bool half=nativeHalf(native_legacy_surface_format(surface),native_legacy_surface_planes(surface));
        if(half) {
            // Every 32nd half-float frame: the centre pixel's four raw components and the sample count, for the boot log. They tell
            // whether a compositor writes linear or encoded values (a mid grey is 0.214 linear and 0.5 encoded).
            static uint32_t tick;
            if((tick++&31)==0) {
                uint16_t pixel[4]={};
                IOMemoryDescriptor *descriptor=OSDynamicCast(IOMemoryDescriptor,memory);
                const uint64_t offset=(uint64_t)(height/2)*sourceStride+(uint64_t)(width/2)*8;
                if(descriptor && offset+8<=descriptor->getLength() && descriptor->readBytes(offset,pixel,8)==8) {
                    native_legacy_center_half[0]=(uint64_t)pixel[0]|(uint64_t)pixel[1]<<16|(uint64_t)pixel[2]<<32|(uint64_t)pixel[3]<<48;
                    native_legacy_center_half[1]=native_legacy_center_half[1]+1;
                }
            }
        }
        if(directOn && !half && !gpuBypass && latchRequest)stat(5);
        if(directOn && !half && !gpuBypass && !latchRequest) {
            if(!fenceRetry && !gpuWrote(request)) {transferred=true;return;}
            const int slot=directSlot(surface,memory);
            if(slot>=0) {
                native_legacy_swap_stage(1);
                flip(directSlots[slot].iova,uint32_t(sourceStride));directBoot=false;
                native_legacy_direct[0]=native_legacy_direct[0]+1;countFormat(5);
                stat(9);note(4,slot,request);noteFlipDelay(request);
                shadowValid=false;pendingSlot=slot;latchRequest=request;transferred=true;
                latchStart=mach_absolute_time();latchTimer->setTimeoutUS(500);
                return;
            }
            native_legacy_direct[7]=native_legacy_direct[7]+1;
        }
        directToBoot();
        stat(7);note(7,-1,request);
        if(!gpuBypass && native_legacy_gpu_offer(this,memory,sourceStride,width,height,half?halfOfferFormat():NGP_BGRX8888)) {
            // The GPU writes the scanout memory behind the CPU's back: the differential copy's picture of it is stale from now on.
            native_legacy_swap_stage(1);countFormat(half?7:6);
            shadowValid=false;gpuRequest=request;gpuTraceRequest=traceId(request);gpuLength=length;transferred=true;
            // The compositor renders the next frame only after this swap retires, so retiring at the end of the copy serialized render and
            // copy (int-243: about 4.4 ms render then about 3 ms copy per frame). Retire now: the presenter holds its own reference to this
            // frame's memory, the previous frame's copy has finished (transferred held this one back), and the next swap still waits for
            // the copy because transferred stays set until finishGpuSwap.
            unsigned early=1;PE_parse_boot_argn("early-retire",&early,sizeof(early));
            if(early==1 && retireSwap(request,true)) {
                gpuRetired=true;native_legacy_early_retires=native_legacy_early_retires+1;
            }
            return;
        }
        // Surfaces may be write-combined (iPadOS 27 display surfaces are): reading them uncached costs seconds per frame. Read through
        // a cacheable view, after cleaning and invalidating it so lines from the previous frame are not reused.
        IOMemoryMap *source=memory->map(kIOMapAnywhere|kIOMapReadOnly|kIOMapCopybackCache);
        if(!source || !source->getVirtualAddress() || source->getLength()<allocation) {
            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNoMemory,request,0);return;
        }
        flush_dcache64((addr64_t)source->getVirtualAddress(),(unsigned)source->getLength(),false);
        if(half) {
            if(!native_legacy_prepare_scanout()) {OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;}
            uint64_t copyStart;__asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(copyStart));
            if(!convertHalfRows(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),bootMapping->getLength(),video.v_rowBytes,
                reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,width,height)) {
                OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
            }
            __asm__ volatile("dsb sy" ::: "memory");
            {uint64_t copyEnd;__asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(copyEnd));native_legacy_copy_timing_observed(copyEnd-copyStart,length);}
            shadowValid=false;OSSafeReleaseNULL(source);transferred=true;countFormat(9);
            native_legacy_transfer_observed(kIOReturnSuccess,request,length);
            finishTransfer(request);
            return;
        }
        if(!native_legacy_copy_layout(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),
            bootMapping->getLength(),video.v_rowBytes,reinterpret_cast<const void *>(source->getVirtualAddress()),
            source->getLength(),sourceStride,width,height)) {
            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
        }
        if(!native_legacy_prepare_scanout()) {
            OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnNotReady,request,0);return;
        }
        uint64_t copyStart;__asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(copyStart));
        uint64_t stored=UINT64_MAX;
        {
            // Store only what changed since the previous frame (the scanout memory is slow device memory).
            uint64_t need=(uint64_t)width*height*4;
            // Differential copy is opt-in (fb-diff=1): on hardware it reads the whole source every frame and was not faster
            // than the plain copy (143-285 ms per swap either way), and the first boots with it were followed by an unresponsive
            // lock screen that disappeared with the plain copy (int-005).
            static int diffOff=-1;
            if(diffOff<0){unsigned v=0;PE_parse_boot_argn("fb-diff",&v,sizeof v);diffOff=(v!=1);}
            if(!diffOff && !shadow && need<=(64ull<<20)){shadow=IOMallocAligned((vm_size_t)need,16384);if(shadow){shadowBytes=need;shadowValid=false;}}
            if(!diffOff && shadow && shadowBytes>=need)
                stored=native_legacy_copy_diff(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),
                    bootMapping->getLength(),video.v_rowBytes,reinterpret_cast<const void *>(source->getVirtualAddress()),
                    source->getLength(),sourceStride,width,height,shadow,shadowValid);
            if(stored!=UINT64_MAX)shadowValid=true;
        }
        if(stored==UINT64_MAX) {
            shadowValid=false;
            if(!native_legacy_copy_pixels(reinterpret_cast<volatile void *>(bootMapping->getVirtualAddress()),
                bootMapping->getLength(),video.v_rowBytes,reinterpret_cast<const void *>(source->getVirtualAddress()),
                source->getLength(),sourceStride,width,height)) {
                OSSafeReleaseNULL(source);native_legacy_transfer_observed(kIOReturnBadArgument,request,0);return;
            }
            stored=length;
        }
        __asm__ volatile("dsb sy" ::: "memory");
        {uint64_t copyEnd;__asm__ volatile("isb\n\tmrs %0, cntpct_el0":"=r"(copyEnd));native_legacy_copy_timing_observed(copyEnd-copyStart,stored);}
        OSSafeReleaseNULL(source);transferred=true;countFormat(8);
        native_legacy_transfer_observed(kIOReturnSuccess,request,length);
        finishTransfer(request);
    }
    // The GPU client reported its copy (status 0) or lost it. Success retires the swap like a finished copy; anything else uses the CPU copy.
    void finishGpuSwap(int status) {
        const OriginalLegacySwapRequest *request=gpuRequest;
        if(!request)return;
        gpuRequest=nullptr;
        if(gpuRetired) {
            // The swap retired when the client took it; its copy ending only releases the next frame. A failed copy loses this frame
            // (the next one takes the CPU copy).
            gpuRetired=false;
            if(status==0)native_legacy_transfer_observed(kIOReturnSuccess,request,gpuLength);
            else {native_legacy_early_failures=native_legacy_early_failures+1;native_legacy_gpu_fallback_observed(status);gpuBypass=true;}
            transferred=false;kickSwapQueue();return;
        }
        if(status==0) {
            native_legacy_transfer_observed(kIOReturnSuccess,request,gpuLength);
            finishTransfer(request,true);return;
        }
        native_legacy_gpu_fallback_observed(status);
        transferred=false;gpuBypass=true;kickSwapQueue();
    }
    // Hands the pending head to the unchanged family's completion. Leaves transferred alone: the callers decide when the next frame may go.
    bool retireSwap(const OriginalLegacySwapRequest *request,bool force) {
        unsigned retire=0,cpuPresent=0;
        PE_parse_boot_argn("offline-legacy-retire",&retire,sizeof(retire));
        PE_parse_boot_argn("offline-legacy-cpu-present",&cpuPresent,sizeof(cpuPresent));
        if(!(retire==1 || cpuPresent==1 || force))return false;
        if(!activateOnlyPendingSwap(request))return false;
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
        if(external) {
            if(&native_gpu_trace_enabled && native_gpu_trace_enabled())note(6,-1,request);
            removeValidated(request);
            IOMobileFramebufferLegacy::completeCurrentSwap();
            return true;
        }
#endif
        stat(11);note(6,-1,request);
        removeValidated(request);
        IOMobileFramebufferLegacy::completeCurrentSwap();
        native_legacy_retirement_observed(this);
        return true;
    }
    // Separately gated retirement after a real scanout store, shared by copied and blank frames.
    void finishTransfer(const OriginalLegacySwapRequest *request,bool force=false) {
        // Only after the real copy and store barrier: select the actual pending head and let the unchanged family release it and wake
        // waiters. This reports memory scanout completion, not a panel vblank or hardware fence.
        if(!retireSwap(request,force))return;
        // The unchanged family has retired this generation and released its current reference. Permit the next independently validated
        // single pending frame. Keep the latch set while completion can reenter this method, and whenever retirement remains disabled.
        transferred=false;
        kickSwapQueue();
    }
#if defined(NATIVE_LEGACY_CANCEL_SWAPS) && NATIVE_LEGACY_CANCEL_SWAPS
    // swap_wait_gated gives up on a swap that has not completed in 5 s ("CommandWake didn't happen even after 5 seconds ... cancelling
    // swaps") and calls this first, then cancels its own queue. Forget the swaps this class tracks: a GPU copy that ends later finds no
    // request (finishGpuSwap), a request the family cancelled is no longer its queue's head, so nothing completes twice and the next
    // frame is not held behind the cancelled one. The family only logs the result; the slot used to be a guard that panicked.
    bool cancelSwapsAfterTimeout() override {
        native_legacy_swap_timeouts=native_legacy_swap_timeouts+1;
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
        if(externalLatch) {
            externalLatchCancelled=true;
            // The original family can give the surface back to its writer as
            // soon as cancellation returns. Quiesce any outstanding read.
            if(thread_call_cancel_wait(externalCopyCall)) {
                externalCopy.status=kIOReturnAborted;
                __atomic_store_n(&externalCopy.done,true,__ATOMIC_RELEASE);
            }
        }
#endif
        clearFenceWait();
        fenceTarget=0;fenceCaptured=false;fenceSlow=false;traceGpuComplete=false;
        for(auto &entry: validated)entry=nullptr;
        gpuRequest=nullptr;gpuRetired=false;transferred=false;
#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS
        // macOS names this slot are_timings_enabled: disp_has_no_clients_gated reprograms the display with a dummy swap when it is
        // true. The virtual-machine display answers false, as a display with no timing generator does.
        return false;
#else
        return true;
#endif
    }
#endif
#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS
    // macOS: the family calls this slot (notify_swap_done_gated) as the current swap completes. Its swap info goes to the clients
    // that asked for it (swap_info_notify_dispatch_gated, which calls doSwapInfoNotify per request) unless notifications are held,
    // then the held ones go first. Layout and words as the virtual-machine display fills them: swap ID, then the family's swap time,
    // 0, and the swap's two completion words.
    struct SwapInfo {uint32_t swapID,pad;uint64_t words[5];};
    static_assert(sizeof(SwapInfo)==48,"IOMobileFramebufferLegacy::SwapInfoBlob");
    static constexpr unsigned kSwapInfoRing=6;
    SwapInfo swapInfo[kSwapInfoRing];   // no initializers: IOKit objects are allocated zeroed (see validatedAt)
    unsigned swapInfoRead,swapInfoWrite;
    IOReturn collectCompletionReports(uint32_t swapID,void *,uint32_t *,uint32_t) override {
        auto self=reinterpret_cast<unsigned char *>(this);
        const unsigned char *swap=nullptr;memcpy(&swap,self+kLegacyCurrentSwap,sizeof(swap));
        uint32_t dropped=0;
        if(swap)memcpy(&dropped,swap+kRequestDropReasons,4);
        if(!swap || dropped)return kIOReturnUnsupported;
        SwapInfo &info=swapInfo[swapInfoWrite];
        info={};info.swapID=swapID;
        memcpy(&info.words[0],self+kLegacySwapInfoTime,8);
        memcpy(&info.words[2],swap+kRequestSwapInfoA,8);
        uint32_t second=0;memcpy(&second,swap+kRequestSwapInfoB,4);info.words[3]=second;
        uint16_t held=0;memcpy(&held,self+kLegacySwapInfoHeld,2);
        if(held){swapInfoWrite=(swapInfoWrite+1)%kSwapInfoRing;return kIOReturnSuccess;}
        for(;swapInfoRead!=swapInfoWrite;swapInfoRead=(swapInfoRead+1)%kSwapInfoRing)native_legacy_swap_info_dispatch(this,&swapInfo[swapInfoRead]);
        native_legacy_swap_info_dispatch(this,&info);
        return kIOReturnSuccess;
    }
    // The client's async result: the mask, the swap ID and each word the mask asks for (word 1 is the time since its previous
    // notification), as 64-bit values or, with mask bit 31, 32-bit halves; at most 12 values.
    IOReturn doSwapInfoNotify(void *request,const void *blob) override {
        auto r=static_cast<unsigned char *>(request);
        auto info=static_cast<const SwapInfo *>(blob);
        uint32_t mask=0;memcpy(&mask,r+kNotifyMask,4);
        uint64_t last=0;memcpy(&last,r+kNotifyLastTime,8);
        io_user_reference_t args[12]={mask,info->swapID};
        unsigned count=2;
        for(unsigned word=0;word<5;++word) {
            if(!(mask>>word&1))continue;
            const uint64_t value=word==1?info->words[0]-last:info->words[word];
            const unsigned need=mask>>31?2:1;
            if(count+need>12){IOLog("IOMFB Packer put: ran out of space\n");continue;}
            if(need==2){args[count++]=uint32_t(value);args[count++]=value>>32;}
            else args[count++]=value;
        }
        memcpy(r+kNotifyLastTime,&info->words[0],8);
        return nativeSendAsyncResult(reinterpret_cast<io_user_reference_t *>(r+kNotifyAsyncReference),kIOReturnSuccess,args,count,
                                     kIOUserNotifyOptionCanDrop);
    }
    // Swap info notifications (type 3) keep their word mask in the request; the display has no other notification type.
    IOReturn setNotifyTagMaskGated(uint32_t type,void *request,uint32_t mask) override {
        if(type!=3)return kIOReturnBadArgument;
        memcpy(static_cast<unsigned char *>(request)+kNotifyMask,&mask,4);return kIOReturnSuccess;
    }
    // No factory calibration, frame-info trace or CRC on a GOP scanout.
    IOReturn factoryPortal(void *,task_t) override {return kIOReturnUnsupported;}
    IOReturn executeFactoryConfigurations() override {return kIOReturnUnsupported;}
    IOReturn setFrameInfoNotificationState(void *,bool) override {return kIOReturnSuccess;}
    IOReturn notifyCrcReady(uint32_t) override {return kIOReturnSuccess;}
#else
    IOReturn collectCompletionReports(uint32_t,void *,uint32_t *count,uint32_t) override {
        // The original completion helper passes null optional outputs and
        // ignores this IOReturn. GOP exposes no hardware completion telemetry.
        if(count)*count=0;
        return kIOReturnUnsupported;
    }
#endif
#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS
    bool consoleReleased=false;
#endif
    bool validateSwap(const OriginalLegacySwapRequest *request) override {
        // Qualified original request fields are packed; use memcpy for each
        // access. Accept only one full-frame, untransformed, nonplanar BGRA
        // surface with real original backing memory. No generic capability
        // or success is supplied for other layer/format/geometry contracts.
        auto bytes=reinterpret_cast<const unsigned char *>(request);
        auto word=[&](unsigned offset){uint32_t value=0;memcpy(&value,bytes+offset,4);return value;};
        OSObject *surface=nullptr;unsigned reason=1;bool accepted=false;
        unsigned enabled=0;PE_parse_boot_argn("offline-legacy-validate",&enabled,sizeof(enabled));
        bool available=logicalPM && primary && bootMapping;
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
        if(external)available=externalAccepting;
#endif
        if(enabled==1 && available && request) {
            reason=2;OSObject *surfaces[4]={};memcpy(surfaces,bytes+kRequestSurfaces,sizeof(surfaces));surface=surfaces[0];
            uint32_t width=0,height=0;getDisplayDimensions(&width,&height);
            if(surface && surface->metaCast("IOSurface") && !surfaces[1] && !surfaces[2] && !surfaces[3] &&
               native_legacy_single_layer_state(word(kRequestMasks),word(kRequestMasks+4),word(kRequestMasks+8))) {
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
                if(external) {
                    ExternalFrame frame;
                    accepted=externalFrameLayout(request,surface,native_legacy_surface_descriptor(surface),frame,reason);
                } else
#endif
                {
                    reason=3;bool rectangles=true;
                    const unsigned rectOffsets[]={kRequestRect0,kRequestRect1};
                    for(unsigned offset: rectOffsets) {
                        uint32_t rect[4]={};memcpy(rect,bytes+offset,sizeof(rect));
                        rectangles=rectangles && rect[0]==0 && rect[1]==0 && rect[2]==width && rect[3]==height;
                    }
                    bool options=true;for(unsigned offset=kRequestOptions;offset<=kRequestOptions+8;offset+=4)options=options && word(offset)==0;
                    if(width && height && rectangles && options && word(kRequestDims)==width && word(kRequestDims+4)==height) {
                        reason=4;
                        IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);
                        // A surface larger than the display (rows or lines padded to the GPU's alignment) is accepted: only the visible rectangle,
                        // which the request's rectangles already name as the whole display, is copied.
                        const uint32_t format=native_legacy_surface_format(surface),planes=native_legacy_surface_planes(surface);
                        if(native_legacy_surface_width(surface)>=width && native_legacy_surface_height(surface)>=height &&
                           nativeScanoutFormat(format,planes) &&
                           memory && memory->metaCast("IOMemoryDescriptor") &&
                           native_legacy_surface_bounds(width,height,native_legacy_surface_stride(surface),
                               native_legacy_surface_allocation(surface),memory->getLength())) {
                            reason=0;accepted=true;
                            countFormat(nativeHalf(format,planes)?2:format==0x26424741?1:0);
                        } else {
                            if(!nativeScanoutFormat(format,planes)) {countFormat(3);native_legacy_formats[4]=format;}
                            native_legacy_surface_rejected(native_legacy_surface_width(surface),native_legacy_surface_height(surface),
                                native_legacy_surface_format(surface),native_legacy_surface_planes(surface),native_legacy_surface_stride(surface),
                                native_legacy_surface_allocation(surface),memory?memory->getLength():0);
                        }
                    }
                }
            }
        }
        if(!accepted && reason==2 && !surface && enabled==1) {
            // No surface in any slot and every updated layer disabled over black: present a blank screen.
            OSObject *none[4]={};memcpy(none,bytes+kRequestSurfaces,sizeof(none));
            uint32_t width=0,height=0;getDisplayDimensions(&width,&height);
            bool options=true;for(unsigned offset=kRequestOptions;offset<=kRequestOptions+8;offset+=4)options=options && word(offset)==0;
            if(!none[0] && !none[1] && !none[2] && !none[3] && width && height && options &&
               word(kRequestDims)==width && word(kRequestDims+4)==height && native_legacy_blank_state(word(kRequestMasks),word(kRequestMasks+4),word(kRequestMasks+8))) {
                reason=5;accepted=true;
            }
        }
        NativeGpuScanoutFence producer{};
#if defined(NATIVE_LEGACY_SURFACE_ID)
        // Consume on the validation thread, before the work loop can advance
        // the request. A different surface or a rejected swap uses no claim.
        if(&native_adreno_take_scanout_fence) {
            const bool direct=accepted && surface && (directOn
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
                || (external && externalLink.submitXr10)
#endif
            );
            if(!native_adreno_take_scanout_fence(direct?native_legacy_surface_id(surface):0,
                direct?native_legacy_surface_format(surface):0,
                direct?uint32_t(native_legacy_surface_width(surface)):0,
                direct?uint32_t(native_legacy_surface_height(surface)):0,&producer))producer={};
        }
#endif
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
        if(external) {
            if(accepted) {
                addValidated(request,producer);
                if(&native_gpu_trace_enabled && native_gpu_trace_enabled())note(1,-1,request);
            }
            else {
                removeValidated(request);
                if(++externalRejected<=8 && request) {
                    printf("[dp desktop] swap rejected reason=%u dims=%ux%u src=%u,%u %ux%u dst=%u,%u %ux%u options=%x/%x/%x\n",
                        reason,word(kRequestDims),word(kRequestDims+4),
                        word(kRequestRect0),word(kRequestRect0+4),word(kRequestRect0+8),word(kRequestRect0+12),
                        word(kRequestRect1),word(kRequestRect1+4),word(kRequestRect1+8),word(kRequestRect1+12),
                        word(kRequestOptions),word(kRequestOptions+4),word(kRequestOptions+8));
                    if(surface && surface->metaCast("IOSurface")) {
                        auto *memory=native_legacy_surface_descriptor(surface);
                        printf("[dp desktop] rejected surface format=%08x planes=%u size=%llux%llu stride=%llu bytes=%llu\n",
                            native_legacy_surface_format(surface),native_legacy_surface_planes(surface),
                            native_legacy_surface_width(surface),native_legacy_surface_height(surface),
                            native_legacy_surface_stride(surface),memory?memory->getLength():0);
                    }
                }
            }
            return accepted;
        }
#endif
        if(accepted){
            // The OS's compositor now owns the panel: the kernel console stops drawing into the framebuffer and stays on the serial
            // console, as IOFramebuffer does when the window server takes a Mac's display over. With vc-text=1 (text console on the
            // boot framebuffer), console lines kept landing over the compositor's frames (macOS run35).
#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS
            if(!consoleReleased){consoleReleased=true;PE_initialize_console(nullptr,kPEDisableScreen);}
#endif
            addValidated(request,producer);stat(0);note(1,-1,request);const unsigned depth=validatedCount();if(depth>native_legacy_swapstat[15])native_legacy_swapstat[15]=depth;}
        else removeValidated(request);
        native_legacy_swap_validation_observed(accepted,reason,request,surface);return accepted;
    }
    // The original slot-188 caller passes a uint32_t output and consumes an
    // IOReturn. Its implementation assumes an AppleARMIODevice provider.
    // Query our actual generic provider instead; GOP supplies no dot pitch.
    IOReturn getDotPitch(uint32_t *pitch) override {
        if(!pitch)return kIOReturnBadArgument;
        *pitch=0;IOService *provider=getProvider();if(!provider)return kIOReturnNotReady;
        OSObject *property=provider->getProperty("dot-pitch");
        if(!property)return kIOReturnNotFound;
        OSData *data=OSDynamicCast(OSData,property);
        if(!data || data->getLength()!=sizeof(*pitch))return kIOReturnBadArgument;
        memcpy(pitch,data->getBytesNoCopy(),sizeof(*pitch));return kIOReturnSuccess;
    }
    // Selector 74 enumerates optional frame-info trace keys, not display
    // modes. This backend implements no trace-key subscription contract.
    IOReturn supportedFrameInfo(uint32_t,uint32_t *count,char *key,uint32_t *mask) override {
        if(!count || !key || !mask)return kIOReturnBadArgument;
        *count=0;*mask=0;bzero(key,64);return kIOReturnUnsupported;
    }
    IOReturn newUserClient(task_t task,void *security,UInt32 type,IOUserClient **client) override {
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
        if(external) {
            const auto status=IOMobileFramebufferLegacy::newUserClient(task,security,type,client);
            if(status!=kIOReturnSuccess || native_legacy_dp_debug())printf("[dp desktop] client type=%u status=%x\n",type,status);
            return status;
        }
#endif
        native_legacy_client_enter(task,type);
        IOReturn status=IOMobileFramebufferLegacy::newUserClient(task,security,type,client);
        native_legacy_client_observed(status,status==kIOReturnSuccess && client?*client:nullptr);return status;
    }
    bool startHardware() override {
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
        if(external)return true; // The connector owns hardware only while trained.
#endif
        unsigned enabled=0;
        PE_parse_boot_argn("offline-legacy-gop",&enabled,sizeof(enabled));
        if(enabled!=1)return false;
        PE_Video video={};IOService *provider=getProvider();
        if(!provider || PE_current_console(&video) || !video.v_baseAddr ||
           !video.v_width || !video.v_height || video.v_depth!=32 || video.v_rotate ||
           video.v_width>16384 || video.v_height>16384 || video.v_rowBytes<video.v_width*4 ||
           video.v_rowBytes>UINT64_MAX/video.v_height)return false;
        IOMemoryMap *mapping=provider->mapDeviceMemoryWithIndex(0,kIOMapInhibitCache);
        if(!mapping)return false;
        bool valid=mapping->getVirtualAddress() && mapping->getPhysicalAddress()==video.v_baseAddr &&
                   mapping->getLength()==video.v_rowBytes*video.v_height;
        if(valid) {
            installBootDimensions((uint32_t)video.v_width,(uint32_t)video.v_height);
            uint32_t width=0,height=0;getDisplayDimensions(&width,&height);
            valid=width==video.v_width && height==video.v_height;
            if(valid) {
                OSSafeReleaseNULL(bootMapping);bootMapping=mapping;mapping=nullptr;primary=video.v_display==1;
                valid=native_legacy_gop_mapping_observed(this,bootMapping,width,height);
#if defined(NATIVE_LEGACY_DEFAULT_SURFACE) && NATIVE_LEGACY_DEFAULT_SURFACE
                // The family calls its void slot 316 after startHardware. Our backend supplies the client's default surface.
                if(valid)valid=installDefaultSurface(width,height);
#endif
#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS
                if(valid && !publishDisplayAttributes(width,height))IOLog("NativeLegacyDisplay: display attributes not published\n");
                if(valid)publishDisplayContainer(width,height);
                // The panel is always connected: reported plugged in, as Apple's virtual-machine display does in start_hardware. While the
                // state stays unplugged, WindowServer keeps this display disabled and composites a virtual main display (macOS-DroidVM).
                if(valid)native_legacy_hotplug_notify(this,1);
#endif
            }
        }
        OSSafeReleaseNULL(mapping);return valid;
    }
#if (defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS) || defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
    static bool putNumber(OSDictionary *d,const char *key,uint64_t value,unsigned bits=32) {
        OSNumber *n=OSNumber::withNumber(value,bits);bool ok=n && d->setObject(key,n);OSSafeReleaseNULL(n);return ok;
    }
    static bool putPipeLimit(OSDictionary *dictionary,const char *key,uint32_t limit) {
        OSArray *values=OSArray::withCapacity(1);
        OSNumber *value=OSNumber::withNumber(limit,32);
        const bool ok=values && value && values->setObject(value) && dictionary->setObject(key,values);
        OSSafeReleaseNULL(value);
        OSSafeReleaseNULL(values);
        return ok;
    }
    bool publishSourceLimits(bool externalPipe) {
        OSDictionary *source=OSDictionary::withCapacity(externalPipe?7:5);
        // QuartzCore clamps logical scale against the single pipe's source
        // dimensions. The rectangle renderer accepts a UHD compose surface
        // and scales it into the EDID scanout mode.
        constexpr uint32_t pipeWidth=3840,pipeHeight=2160;
        const bool ok=source && putNumber(source,"MaxSrcBufferWidth",16384) &&
            putNumber(source,"MaxSrcBufferHeight",16384) &&
            putNumber(source,"MaxSrcRectWidth",externalPipe?pipeWidth:8192) &&
            putNumber(source,"MaxSrcRectTotal",externalPipe?pipeWidth*pipeHeight:0) &&
            putNumber(source,"IOMFBMaxCompressedSizeInBytes",0) &&
            (!externalPipe || (putPipeLimit(source,"MaxSrcRectWidthForPipe",pipeWidth) &&
                               putPipeLimit(source,"MaxSrcRectHeightForPipe",pipeHeight))) &&
            setProperty("IOMFBMaxSrcPixels",source);
        OSSafeReleaseNULL(source);
        return ok;
    }
    static bool putString(OSDictionary *d,const char *key,const char *value) {
        OSString *v=OSString::withCString(value);bool ok=v && d->setObject(key,v);OSSafeReleaseNULL(v);return ok;
    }
    static OSDictionary *point(uint32_t x,uint32_t y) {
        OSDictionary *d=OSDictionary::withCapacity(3);
        if(d && (!putNumber(d,"X",x) || !putNumber(d,"Y",y)))OSSafeReleaseNULL(d);
        return d;
    }
    static bool putPoint(OSDictionary *d,const char *key,uint32_t x,uint32_t y) {
        OSDictionary *v=point(x,y);bool ok=v && d->setObject(key,v);OSSafeReleaseNULL(v);return ok;
    }
    // The display as macOS reads it: one timing element and one color element, the display attributes, the transport and the
    // source and scaling limits, as the virtual-machine display (AppleParavirtDisplay) publishes them for its single mode.
    // What is measured: the active size is the GOP mode this backend scans out, the refresh rate is the rate of its own refresh
    // tick (vsync=, 60 by default). What is derived: the blanking, from the CVT reduced-blanking rule for that size (a GOP display
    // has no timing generator), and the pixel clock from it. The color element is 8-bit RGB SDR with sRGB chromaticities. The
    // physical size comes only from the provider's dot pitch; without one it is left out, as no panel size is known here.
    bool publishDisplayAttributes(uint32_t width,uint32_t height,const NativeExternalDisplayLink *link=nullptr) {
        unsigned hz=60;PE_parse_boot_argn("vsync",&hz,sizeof(hz));if(!hz || hz>240)hz=60;
        const uint32_t hfront=link?link->hfront:48, hsync=link?link->hsync:32, hback=link?link->hback:80;
        const uint32_t vfront=link?link->vfront:3, vsync=link?link->vsync:6, vback=link?link->vback:14;
        const uint32_t hTotal=width+hfront+hsync+hback, vTotal=height+vfront+vsync+vback;
        const uint64_t pixelsPerFrame=uint64_t(hTotal)*vTotal;
        const uint32_t clock=link?link->pixelKHz*1000:uint32_t(pixelsPerFrame*hz);
        uint32_t timingData[20]={};
        timingData[1]=hTotal;timingData[2]=width;timingData[3]=hsync;timingData[4]=hback;timingData[5]=hfront;
        timingData[7]=link?!link->hlow:1;
        timingData[9]=vTotal;timingData[10]=height;timingData[11]=vsync;timingData[12]=vback;timingData[13]=vfront;
        timingData[14]=uint32_t((uint64_t(clock)<<16)/pixelsPerFrame);
        timingData[15]=link && !link->vlow;
        timingData[17]=clock;
        OSObject *timing=native_legacy_ioav_timing(timingData,2,4);
        OSObject *color=native_legacy_ioav_color(2,8,0,0,0,16,false,nullptr,nullptr,nullptr,nullptr);
        OSDictionary *attributes=OSDictionary::withCapacity(16),*product=OSDictionary::withCapacity(8),*chromaticity=OSDictionary::withCapacity(3);
        OSDictionary *white=point(20493,21561),*transport=OSDictionary::withCapacity(2),*scaling=OSDictionary::withCapacity(2);
        OSArray *colors=OSArray::withCapacity(1),*timings=OSArray::withCapacity(1),*timingColors=OSArray::withCapacity(1);
        bool done=false;
        do {
            if(!timing || !color || !attributes || !product || !chromaticity || !white || !transport || !scaling ||
               !colors || !timings || !timingColors)break;
            auto ident=[](OSObject *element,uint64_t id){
                auto base=reinterpret_cast<uint8_t *>(element);uint32_t score=(uint32_t)id;
                memcpy(base+kIOAVElementID,&id,8);memcpy(base+kIOAVElementScore,&score,4);
            };
            ident(color,kDisplayColorID);ident(timing,kDisplayTimingID);
            if(!colors->setObject(color) || !timingColors->setObject(color) || !timings->setObject(timing))break;
            native_legacy_ioav_timing_colors(timing,timingColors);
            if(link && link->edidBytes>=128) {
                const auto *edid=link->edid;
                const unsigned vendor=(edid[8]<<8)|edid[9];
                const char maker[]={char('A'-1+((vendor>>10)&31)),char('A'-1+((vendor>>5)&31)),char('A'-1+(vendor&31)),0};
                const uint32_t code=edid[10]|(edid[11]<<8);
                uint32_t serial=0;memcpy(&serial,edid+12,sizeof(serial));
                char name[14]="DP Display";
                for(unsigned offset=54;offset<=108;offset+=18) {
                    if(edid[offset] || edid[offset+1] || edid[offset+2] || edid[offset+3]!=0xfc)continue;
                    unsigned length=0;
                    while(length<13 && edid[offset+5+length]>=32 && edid[offset+5+length]<127) {
                        name[length]=edid[offset+5+length];
                        ++length;
                    }
                    if(length)name[length]=0;
                    break;
                }
                if(!putString(product,"ManufacturerID",maker) || !putNumber(product,"ProductID",code) ||
                   !putNumber(product,"SerialNumber",serial) || !putString(product,"ProductName",name))break;
            } else if(!putString(product,"ManufacturerID","UNX") || !putNumber(product,"ProductID",0) ||
                      !putNumber(product,"SerialNumber",0) || !putString(product,"ProductName","UniXNU Display"))break;
            if(!putPoint(chromaticity,"Red",41943,21627) || !putPoint(chromaticity,"Green",19661,39322) ||
               !putPoint(chromaticity,"Blue",9830,3932) || !putNumber(white,"Gamma",144179))break;
            if(!attributes->setObject("SupportsPQEOTF",kOSBooleanFalse) || !attributes->setObject("ProductAttributes",product) ||
               !attributes->setObject("Chromaticity",chromaticity) || !attributes->setObject("DefaultColorSpaceIsSRGB",kOSBooleanFalse) ||
               !attributes->setObject("DefaultWhitePoint",white) || !attributes->setObject("SupportsStandby",kOSBooleanTrue) ||
               !putNumber(attributes,"ContinuousFrequencySupport",3) ||
               !putNumber(attributes,"NativeFormatHorizontalPixels",width) || !putNumber(attributes,"NativeFormatVerticalPixels",height) ||
               !putNumber(attributes,"PreciseAspectRatio",((uint64_t)width<<16)/height))break;
            uint32_t pitch=0;
            if(link && link->edidBytes>=128 && link->edid[21] && link->edid[22]) {
                if(!putNumber(attributes,"MaxHorizontalImageSize",link->edid[21]) ||
                   !putNumber(attributes,"MaxVerticalImageSize",link->edid[22]))break;
            } else if(!link && getDotPitch(&pitch)==kIOReturnSuccess && pitch) {
                // Dot pitch in dots per inch; image size in centimetres.
                if(!putNumber(attributes,"MaxHorizontalImageSize",(width*254ULL/pitch+50)/100) ||
                   !putNumber(attributes,"MaxVerticalImageSize",(height*254ULL/pitch+50)/100))break;
            }
            if(!putString(transport,"Upstream",link?"DisplayPort":"Other") || !putString(transport,"Downstream","Other"))break;
            if(!putNumber(scaling,"RGBLayer_MinScaleFraction",4) || !putNumber(scaling,"RGBLayer_MaxScale",4))break;
            done=setProperty("DisplayAttributes",attributes) && setProperty("Transport",transport) && setProperty("ColorElements",colors) &&
                 setProperty("TimingElements",timings) &&
                 (link || (publishSourceLimits(false) && setProperty("IOMFBScalingLimits",scaling)));
        } while(false);
        OSSafeReleaseNULL(attributes);OSSafeReleaseNULL(product);OSSafeReleaseNULL(chromaticity);OSSafeReleaseNULL(white);
        OSSafeReleaseNULL(transport);OSSafeReleaseNULL(scaling);OSSafeReleaseNULL(colors);
        OSSafeReleaseNULL(timings);OSSafeReleaseNULL(timingColors);OSSafeReleaseNULL(color);OSSafeReleaseNULL(timing);
        return done;
    }
#endif
#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS
    // The display's container identifier, as macOS ties a touch screen to its display: WindowServer (WSHIDDisplayEventListener) takes
    // a digitizer's kUSBContainerID string as a UUID and finds the display whose CoreDisplay container ID equals it
    // (CGXDisplayDeviceWithContainerID). CoreDisplay reads that ID (IODisplayCreateInfoDictionary, "ContainerID") from the IODisplayEDID of
    // the first IODisplay at or below the display's service: the Container ID data block (tag 0x29, revision 0, 16 bytes) of a
    // DisplayID extension (tag 0x70). So a display object of the original IOGraphicsFamily class, never started or registered (no
    // IOGraphics display behavior), sits below this framebuffer with a 256-byte EDID: a base block describing the scanned-out mode
    // (the same derived timing as the timing element) and that extension. The touch screen (ShengHidInput) publishes the same UUID.
    static void containerID(uint8_t uuid[16]) {
        // FNV-1a of /chosen/unique-chip-id, then of the label; name-based (version 5 bits), RFC 4122 variant. The touch device makes it the
        // same way (NativeHidInput.cpp); without a chip id both use the label alone.
        uint64_t seed=0;
        if(IORegistryEntry *chosen=IORegistryEntry::fromPath("/chosen",gIODTPlane)) {
            OSData *id=OSDynamicCast(OSData,chosen->getProperty("unique-chip-id"));
            if(id && id->getLength()>=sizeof(seed))memcpy(&seed,id->getBytesNoCopy(),sizeof(seed));
            chosen->release();
        }
        static const char label[]="builtin-display-container";
        uint64_t h=0xcbf29ce484222325ull;
        for(unsigned i=0;i<8;++i)h=(h^((seed>>(8*i))&0xff))*0x100000001b3ull;
        for(unsigned half=0;half<2;++half) {
            for(const char *c=label;*c;++c)h=(h^(uint8_t)*c)*0x100000001b3ull;
            h=(h^half)*0x100000001b3ull;
            for(unsigned i=0;i<8;++i)uuid[half*8+i]=(uint8_t)(h>>(8*i));
        }
        uuid[6]=(uint8_t)((uuid[6]&0x0f)|0x50);uuid[8]=(uint8_t)((uuid[8]&0x3f)|0x80);
    }
    void publishDisplayContainer(uint32_t width,uint32_t height) {
        uint8_t edid[256]={};
        static const uint8_t header[8]={0x00,0xff,0xff,0xff,0xff,0xff,0xff,0x00};
        memcpy(edid,header,8);
        edid[8]=0x55;edid[9]=0xd8;            // manufacturer "UNX", as the display attributes' ManufacturerID
        edid[10]=0x01;                         // product 1
        edid[17]=2026-1990;edid[18]=1;edid[19]=4;   // EDID 1.4
        edid[20]=0xa0;                         // digital, 8 bits per color
        uint32_t pitch=0;
        uint32_t widthMm=0,heightMm=0;
        if(getDotPitch(&pitch)==kIOReturnSuccess && pitch){widthMm=(uint32_t)(width*254ULL/pitch/10);heightMm=(uint32_t)(height*254ULL/pitch/10);}
        edid[21]=(uint8_t)((widthMm+5)/10>255?255:(widthMm+5)/10);edid[22]=(uint8_t)((heightMm+5)/10>255?255:(heightMm+5)/10);
        edid[23]=120;                          // gamma 2.2
        edid[24]=0x02;                         // RGB 4:4:4; the preferred timing is the native mode
        static const uint8_t srgb[10]={0xee,0x91,0xa3,0x54,0x4c,0x99,0x26,0x0f,0x50,0x54};
        memcpy(edid+25,srgb,10);
        for(unsigned i=38;i<54;++i)edid[i]=0x01;   // no standard timings
        // Detailed timing: the derived reduced-blanking timing of publishDisplayAttributes (blanking 160 x 23, sync 32 x 6, front 48 x 3).
        unsigned hz=60;PE_parse_boot_argn("vsync",&hz,sizeof(hz));if(!hz || hz>240)hz=60;
        const uint32_t hBlank=160,vBlank=23,hFront=48,hSync=32,vFront=3,vSync=6;
        uint64_t clock=(uint64_t)(width+hBlank)*(height+vBlank)*hz/10000;if(clock>0xffff)clock=0xffff;
        uint8_t *d=edid+54;
        d[0]=(uint8_t)clock;d[1]=(uint8_t)(clock>>8);
        d[2]=(uint8_t)width;d[3]=(uint8_t)hBlank;d[4]=(uint8_t)(((width>>8)&0xf)<<4|((hBlank>>8)&0xf));
        d[5]=(uint8_t)height;d[6]=(uint8_t)vBlank;d[7]=(uint8_t)(((height>>8)&0xf)<<4|((vBlank>>8)&0xf));
        d[8]=(uint8_t)hFront;d[9]=(uint8_t)hSync;d[10]=(uint8_t)((vFront&0xf)<<4|(vSync&0xf));d[11]=0;
        d[12]=(uint8_t)widthMm;d[13]=(uint8_t)heightMm;d[14]=(uint8_t)(((widthMm>>8)&0xf)<<4|((heightMm>>8)&0xf));
        d[17]=0x1a;                            // digital separate sync, h- v+ (CVT reduced blanking)
        static const uint8_t name[18]={0,0,0,0xfc,0,'U','n','i','X','N','U','\n',' ',' ',' ',' ',' ',' '};
        memcpy(edid+72,name,18);
        for(unsigned at=90;at<126;at+=18)edid[at+3]=0x10;   // dummy descriptors
        edid[126]=1;
        uint8_t *x=edid+128;
        x[0]=0x70;x[1]=0x20;x[2]=19;x[3]=0;x[4]=0;   // DisplayID 2.0 section: 19 bytes of data blocks
        x[5]=0x29;x[6]=0;x[7]=16;containerID(x+8);
        unsigned sum=0;for(unsigned i=1;i<24;++i)sum+=x[i];x[24]=(uint8_t)(0x100-(sum&0xff));
        for(unsigned block=0;block<2;++block) {
            unsigned total=0;for(unsigned i=0;i<127;++i)total+=edid[block*128+i];edid[block*128+127]=(uint8_t)(0x100-(total&0xff));
        }
        // The display's UUID, read by QuartzCore's IOMFB display (IOMobileFramebufferCopyProperty "IOMFBUUID", a string) before it makes
        // one up. WindowServer ties a touch screen to the display whose UUID is the digitizer's "displayUUID" property
        // (WSHIDDisplayEventListener::handle_digitizer_added; macOS run41: "no usable displayUUID property; treating as no digitizer
        // added"), so the framebuffer gives the one the touch device publishes: the container UUID.
        {
            uint8_t u[16];containerID(u);char text[37];
            snprintf(text,sizeof(text),"%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",u[0],u[1],u[2],u[3],u[4],u[5],u[6],u[7],
                     u[8],u[9],u[10],u[11],u[12],u[13],u[14],u[15]);
            setProperty("IOMFBUUID",text);
        }
        OSData *data=OSData::withBytes(edid,sizeof(edid));
        if(!data)return;
        setProperty("NativeDisplayEDID",data);   // kept for the worker below, which attaches the display object
        data->release();
        retain();
        thread_t thread=nullptr;
        if(kernel_thread_start(attachDisplayObject,this,&thread)==KERN_SUCCESS)thread_deallocate(thread);
        else release();
    }
    // The IODisplay class is IOGraphicsFamily's, loaded here if nothing has loaded it yet (outside the framebuffer's start).
    static void attachDisplayObject(void *context,wait_result_t) {
        NativeLegacyDisplay *self=static_cast<NativeLegacyDisplay *>(context);
        const OSReturn loaded=OSKextLoadKextWithIdentifier("com.apple.iokit.IOGraphicsFamily");
        OSObject *object=(loaded==kOSReturnSuccess || loaded==kOSKextReturnStartStopError)?OSMetaClass::allocClassWithName("IODisplay"):nullptr;
        IOService *display=OSDynamicCast(IOService,object);
        OSData *edid=OSDynamicCast(OSData,self->getProperty("NativeDisplayEDID"));
        bool attached=false;
        if(display && edid && display->init()) {
            const uint8_t *bytes=static_cast<const uint8_t *>(edid->getBytesNoCopy());
            display->setProperty("IODisplayEDID",edid);
            display->setProperty("DisplayVendorID",(unsigned long long)(bytes[8]<<8|bytes[9]),32);
            display->setProperty("DisplayProductID",(unsigned long long)(bytes[10]|bytes[11]<<8),32);
            display->setName("NativeDisplay");
            attached=display->attach(self);
        }
        IOLog("NativeLegacyDisplay: display object %s (kext %d)\n",attached?"attached":"not attached",(int)loaded);
        OSSafeReleaseNULL(object);
        self->release();
        thread_terminate(current_thread());
    }
    // Family slots whose IOMobileFramebufferLegacy code answers kIOReturnUnsupported and that macOS's display clients call to bring
    // the display up, implemented as the virtual-machine display does. The mode is the one color and timing element published
    // above; the active size stays the GOP mode the backend scans out.
    uint32_t colorRemapMode=6;   // what the family's get_color_remap_mode answers before any change
    IOReturn setDigitalOutMode(uint32_t colorID,uint32_t timingID) override {
        if(colorID!=kDisplayColorID || timingID!=kDisplayTimingID)return kIOReturnBadArgument;
        uint32_t width=0,height=0;getDisplayDimensions(&width,&height);
        setProperty("DisplayWidth",width,32);setProperty("DisplayHeight",height,32);setProperty("DPTimingModeId",timingID,32);
        return kIOReturnSuccess;
    }
    IOReturn setDisplayDevice(uint32_t) override {return kIOReturnSuccess;}
    // No gamma hardware: the scanout is the surface as given. The family's get_gamma_table keeps answering unsupported.
    IOReturn setGammaTable(void *) override {return kIOReturnSuccess;}
    IOReturn setColorRemapMode(uint32_t mode) override {colorRemapMode=mode;return kIOReturnSuccess;}
    IOReturn getColorRemapMode(uint32_t *mode) override {if(!mode)return kIOReturnBadArgument;*mode=colorRemapMode;return kIOReturnSuccess;}
    // No color matrix hardware either; the compositor's matrix is accepted, as the virtual-machine display accepts it.
    IOReturn swapSetColorMatrix(void *,uint32_t,uint32_t) override {return kIOReturnSuccess;}
#endif
#define LEAF(n) __attribute__((noreturn,noinline)) void opaque##n() override { native_legacy_backend_guard(n,this,__builtin_return_address(0)); }
    NATIVE_LEGACY_LEAVES(LEAF)
#undef LEAF
};
OSDefineMetaClassAndStructors(NativeLegacyDisplay,IOMobileFramebufferLegacy)
extern "C" void native_legacy_direct_snapshot(void) {if(gDirectDisplay)gDirectDisplay->snapshot();}
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
extern "C" IOReturn native_legacy_panel_route_dma(bool dma) {
    IOSimpleLock *lock=__atomic_load_n(&gFenceIrqLock,__ATOMIC_ACQUIRE);
    if(!lock)return kIOReturnNotReady;
    const auto state=IOSimpleLockLockDisableInterrupt(lock);
    NativeLegacyDisplay *display=gFenceIrqOwner;
    IOWorkLoop *loop=display?display->fenceIrqLoop:nullptr;
    if(loop){display->retain();loop->retain();}
    IOSimpleLockUnlockEnableInterrupt(lock,state);
    if(!loop)return kIOReturnNotReady;
    const IOReturn result=loop->runAction([](OSObject *owner,void *expected,void *route,void *,void *)->IOReturn {
        auto *display=static_cast<NativeLegacyDisplay *>(owner);
        if(display->fenceIrqLoop!=expected)return kIOReturnNotReady;
        return display->routePanelDma(route!=nullptr);
    },display,loop,dma?display:nullptr);
    loop->release();display->release();
    return result;
}
#endif

IOService *native_legacy_display_allocate(void) {return new NativeLegacyDisplay;}
extern "C" void native_legacy_gpu_complete(void *display,int status) {if(display)static_cast<NativeLegacyDisplay *>(display)->gpuComplete(status);}
#if defined(NATIVE_LEGACY_EXTERNAL_DISPLAY)
static NativeLegacyDisplay *externalDisplay;
extern "C" IOReturn native_legacy_external_publish(IOService *provider) {
    if(!provider)return kIOReturnBadArgument;
    auto *display=new NativeLegacyDisplay;
    if(!display || !display->init()) {
        OSSafeReleaseNULL(display);
        return kIOReturnNoMemory;
    }
    const auto status=display->startExternal(provider);
    if(status!=kIOReturnSuccess) {
        display->release();
        return status;
    }
    __atomic_store_n(&externalDisplay,display,__ATOMIC_RELEASE);
    display->registerExternal();
    return kIOReturnSuccess;
}

extern "C" IOReturn native_legacy_external_connect(const NativeExternalDisplayLink *link) {
    auto *display=__atomic_load_n(&externalDisplay,__ATOMIC_ACQUIRE);
    return display?display->setExternalLink(link):kIOReturnNotFound;
}

extern "C" bool native_legacy_external_client(IOUserClient *client) {
    auto *display=__atomic_load_n(&externalDisplay,__ATOMIC_ACQUIRE);
    return display && client && client->getProvider()==display;
}
#endif
