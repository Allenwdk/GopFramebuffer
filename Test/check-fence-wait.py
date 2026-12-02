#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Run the display's actual fence-wait and cancellation methods with a fake GPU."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

source = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[1] / 'NativeLegacyDisplay.cpp'
text = source.read_text()
methods = []
# The cancellation method includes a platform conditional and ends at its closing brace.
for start, end, keep in [('    void disarmFenceWatch(', '    IOTimerEventSource *fenceTimer', ''),
                         ('    void clearFenceWait(', '    bool directOn=', ''),
                         ('    bool gpuWrote(', '    static void fenceFired(', ''),
                         ('    bool deferPendingLatch(', '    void latchTick()', ''),
                         ('    bool finishBootFlip()', '    bool vsyncWanted(', ''),
                         ('    bool cancelSwapsAfterTimeout()', '\n    }\n#endif', '\n    }')]:
    at = text.index(start)
    methods.append(text[at:text.index(end, at)].replace(' override', '') + keep)

harness = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include "NativeScanReturn.h"
#include "NativeSnapshotPin.h"
struct OriginalLegacySwapRequest {};
static uint64_t clockNow=1000000;
static uint64_t mach_absolute_time() { return clockNow; }
static void absolutetime_to_nanoseconds(uint64_t time,uint64_t *out) { *out=time; }
static uint32_t native_legacy_direct[14];
static uint64_t native_legacy_e1_stats[14];
static uint64_t native_legacy_swap_timeouts;
static bool queryKnown;
static uint32_t querySubmitted,queryRetired,queryReason;
static bool detail(uint32_t *submitted,uint32_t *retired,uint32_t *extra) {
    extra[2]=queryReason;
    if(queryKnown){*submitted=querySubmitted;*retired=queryRetired;}
    return queryKnown;
}
static bool legacy(uint32_t *submitted,uint32_t *retired) {
    uint32_t extra[3]={};return detail(submitted,retired,extra);
}
static bool (*queryDetail)(uint32_t *,uint32_t *,uint32_t *)=detail;
static bool (*queryLegacy)(uint32_t *,uint32_t *)=legacy;
static bool (*queryScanout)(uint32_t *,uint32_t *,uint32_t *,const uint32_t *)=nullptr;
static unsigned scanoutQueries;
static bool scanout(uint32_t *submitted,uint32_t *retired,uint32_t *extra,const uint32_t *target) {
    if(scanoutQueries++==0)assert(!target);
    else assert(target && *target==180);
    return detail(submitted,retired,extra);
}
#define native_adreno_scanout_fences_detail (*queryScanout)
#define native_adreno_fences_detail (*queryDetail)
#define native_adreno_fences (*queryLegacy)
struct NativeAdrenoSurfaceFenceInfo {
    uint32_t global_submitted,global_retired,ring_done[2],detail_state,surf_target[2],recovery_epoch,flags;
};
static bool (*querySurface)(uint64_t,uint64_t,uint64_t,NativeAdrenoSurfaceFenceInfo *)=nullptr;
#define native_adreno_surface_fence (*querySurface)
static unsigned armed,disarmed;
static void armWatch(uint32_t,uint32_t,uint32_t,bool) {++armed;}
static void disarmWatch() {++disarmed;}
static auto *armDisplayWatch=armWatch;
static auto *disarmDisplayWatch=disarmWatch;
#define native_adreno_arm_display_watch (*armDisplayWatch)
#define native_adreno_disarm_display_watch (*disarmDisplayWatch)
#define native_adreno_fences (*queryLegacy)
enum {GpuTraceDisplayFence=22,GpuTraceScanoutReady=72};
struct NativeGpuScanoutFence {uint64_t faults,suspends;uint32_t fence,ring;uint64_t connection;};
#define NATIVE_LEGACY_SURFACE_ID 1
static unsigned exactState,exactReady;
static unsigned pollExact(const NativeGpuScanoutFence *claim) {
    assert(claim->fence==200 && claim->ring==0);
    return exactState;
}
static unsigned (*pollScanout)(const NativeGpuScanoutFence *)=pollExact;
#define native_adreno_poll_scanout_fence (*pollScanout)
static unsigned lastReason,lastPhase;
static void gpuTraceEvent(unsigned event,unsigned,uint64_t,unsigned fence) {
    assert(event==GpuTraceScanoutReady && fence==200);++exactReady;
}
static void gpuTraceEvent(unsigned event,unsigned,uint64_t,unsigned phase,uint32_t,uint32_t,
                          uint32_t,uint64_t,uint32_t,uint32_t,uint32_t reason) {
    assert(event==GpuTraceDisplayFence);
    lastReason=reason;lastPhase=phase;
}
struct Timer {
    unsigned delay=0,polls=0;
    void setTimeoutUS(unsigned us) {delay=us;++polls;}
    void setTimeoutMS(unsigned ms) {setTimeoutUS(ms*1000);}
    void cancelTimeout() {delay=0;}
};
struct Display {
    struct DirectSlot {uint64_t physical,midPhysical,lastPhysical;};
    struct E1Snapshot {
        bool valid;
        uint32_t globalTarget,surfTarget[2];
        uint64_t startUs,surfReadyUs,globalReadyUs;
        uint16_t flags;
        uint32_t fenceWaitUs;
    } pendingE1{};
    const OriginalLegacySwapRequest *fenceFor=nullptr,*gpuRequest=nullptr,*validated[8]={};
    const OriginalLegacySwapRequest *latchRequest=nullptr;
    NativeGpuScanoutFence swapFences[8]{};
    uint32_t fenceTarget=0;
    uint64_t fenceSince=0;
    bool fenceCaptured=false,fenceSlow=false,traceGpuComplete=false,gpuRetired=false,transferred=false;
    bool e1HaveSurf=false,gopSurfaceFence=true,gopFenceIrq=false,fenceWatchArmed=false;
    uint32_t e1SurfTarget[2]{},e1SurfEpoch=0,lastFenceWaitUs=0;
    uint64_t e1StartUs=0,e1SurfReadyUs=0,e1GlobalReadyUs=0;
    uint16_t e1Flags=0;
    bool phase1=false,latchCoarseWake=false,latchSlow=false,timedKickDeferred=false;
    bool directOn=true,directBoot=true,bootFlipPending=false;
    int shownSlot=-1,pendingSlot=-1,stagedSlot=-1;
    uint64_t vsyncPllAnchor=0,lastConfirmedLatchUs=0,pendingSwapTime=0;
    uint64_t validatedAt[8]{},validatedAtMach[8]{},traceRequestIds[8]{},takenSwaps[8]{};
    native_display::ScanReturn scanReturn;
    native_display::SnapshotPin snapshotPin;
    static constexpr unsigned kCtlFlush=0;
    uint32_t mdp[1]{},panelFlipMask=3,bootIova=0xe3940000,bootStride=12800;
    unsigned bootWrites=0;
    void flip(uint32_t iova,uint32_t stride) {
        assert(iova==0xe3940000 && stride==12800);
        mdp[0]=panelFlipMask;++bootWrites;
    }
    Timer timer,latch;
    Timer *fenceTimer=&timer;
    Timer *latchTimer=&latch,*fenceWakeSource=nullptr;
    bool irqWaiting=false;
    void setFenceIrqWait(bool waiting) {irqWaiting=waiting;}
    unsigned waits=0,passed=0;
    uint64_t traceId(const OriginalLegacySwapRequest *) {return 1;}
    uint64_t nowUs() const {return clockNow/1000;}
    void stat(unsigned) {}
    void obsInc(unsigned) {}
    struct Phase1Write { Phase1Write() {} };
    void clearStaged() {stagedSlot=-1;}
    void armLatchTimer(bool initial) {assert(!initial);latch.setTimeoutUS(150);}
    void note(unsigned event,int,const OriginalLegacySwapRequest *) {if(event==2)++waits;if(event==3)++passed;}
#include "methods.inc"
};
static void query(bool known,uint32_t submitted=0,uint32_t retired=0,uint32_t reason=2) {
    queryKnown=known;querySubmitted=submitted;queryRetired=retired;queryReason=reason;
}
int main() {
    OriginalLegacySwapRequest a,b;
    Display d;
    // Reproduce request 41: known pending target, then a busy query.
    query(true,89,88);
    assert(!d.gpuWrote(&a) && d.fenceTarget==89 && d.timer.delay==200);
    query(false,0,0,1);
    assert(!d.gpuWrote(&a) && !d.traceGpuComplete && lastPhase==4 && lastReason==1);
    assert(d.fenceFor==&a && d.fenceTarget==89 && d.waits==1);
    // A later submission must not move this frame's target.
    query(true,99,88);assert(!d.gpuWrote(&a) && d.fenceTarget==89);
    query(true,99,89);assert(d.gpuWrote(&a) && d.traceGpuComplete && d.passed==1);

    // Initial busy polls have no valid target, including zero.
    query(false,0,0,1);assert(!d.gpuWrote(&b) && !d.fenceCaptured && !d.traceGpuComplete);
    query(true,100,99);assert(!d.gpuWrote(&b) && d.fenceTarget==100);
    query(false,0,0,3);assert(!d.gpuWrote(&b) && d.fenceTarget==100);
    query(true,101,100);assert(d.gpuWrote(&b));
    query(false,0,0,0);assert(!d.gpuWrote(&a)); // Provider not yet published.
    query(true,0,0);assert(d.gpuWrote(&a)); // A successful empty snapshot is complete.

    // A boost notification is still a pending fence. Retries pass the
    // initial target even if more work has since been submitted.
    queryScanout=scanout;
    query(true,180,178,5);
    assert(!d.gpuWrote(&a) && lastReason==5 && d.fenceTarget==180);
    query(true,183,179);
    assert(!d.gpuWrote(&a) && d.fenceTarget==180);
    query(true,184,180);
    assert(d.gpuWrote(&a) && scanoutQueries==3);
    queryScanout=nullptr;

    {
        Display exact;
        exact.validated[0]=&a;
        exact.swapFences[0]={0,0,200,0,1};
        query(true,206,195);
        exactState=1;
        assert(!exact.gpuWrote(&a) && exact.fenceTarget==200);
        exactState=2;
        assert(exact.gpuWrote(&a) && exactReady==1);
        exactState=1;
        assert(!exact.gpuWrote(&a));
        exactState=0; // Recovery invalidated the ring fence.
        assert(!exact.gpuWrote(&a) && exact.fenceTarget==206 && !exact.swapFences[0].fence);
        query(true,209,206);
        assert(exact.gpuWrote(&a) && exactReady==1);
    }

    // Passing 250 ms records the slow wait once, without presenting the frame.
    query(true,120,119);assert(!d.gpuWrote(&a));
    const uint32_t slow=native_legacy_direct[12];
    clockNow+=250000000;
    assert(!d.gpuWrote(&a) && !d.traceGpuComplete && native_legacy_direct[12]==slow+1);
    query(false,0,0,1);clockNow+=250000000;
    assert(!d.gpuWrote(&a) && native_legacy_direct[12]==slow+1 && d.fenceTarget==120);
    query(true,130,120);assert(d.gpuWrote(&a) && d.traceGpuComplete);
    d.fenceWakeSource=&d.timer;d.gopFenceIrq=true;
    query(true,131,130);assert(!d.gpuWrote(&a) && d.timer.delay==2000 && armed==1);
    query(true,132,131);assert(d.gpuWrote(&a) && disarmed==1);
    d.fenceWakeSource=nullptr;d.gopFenceIrq=false;

    // A new head discards the previous head's target and elapsed time.
    query(true,140,139);assert(!d.gpuWrote(&a));
    query(false,0,0,1);assert(!d.gpuWrote(&b) && !d.fenceCaptured && !d.fenceTarget && !d.fenceSlow);
    query(true,150,149);assert(!d.gpuWrote(&b) && d.fenceTarget==150);
    d.validated[0]=&b;d.gpuRequest=&b;d.transferred=true;d.gpuRetired=true;
    assert(d.cancelSwapsAfterTimeout() && !d.timer.delay && !d.fenceFor && !d.fenceCaptured);
    assert(!d.validated[0] && !d.gpuRequest && !d.transferred && !d.gpuRetired && !d.traceGpuComplete);
    // The family may reuse the cancelled request address.
    query(true,160,159);assert(!d.gpuWrote(&b) && d.fenceTarget==160);
    query(true,161,160);assert(d.gpuWrote(&b));

    // Completion comparison retains the GPU's wrapping 32-bit fence semantics.
    query(true,UINT32_MAX,UINT32_MAX-1);assert(!d.gpuWrote(&a));
    query(true,0,0);assert(d.gpuWrote(&a));
    query(true,0,UINT32_MAX);assert(!d.gpuWrote(&b));
    query(true,1,0);assert(d.gpuWrote(&b));

    // Legacy providers also defer failed queries. CPU-only builds keep their path.
    queryDetail=nullptr;
    query(false,0,0,1);assert(!d.gpuWrote(&a));
    query(true,170,169);assert(!d.gpuWrote(&a));
    query(true,171,170);assert(d.gpuWrote(&a));
    queryLegacy=nullptr;assert(d.gpuWrote(&b) && !d.traceGpuComplete && lastReason==4);

    // Cancellation requests the firmware buffer but pins both hardware
    // slots until the DPU acknowledges its flip. Retrying writes only once.
    d.directBoot=false;d.shownSlot=0;d.pendingSlot=1;d.stagedSlot=2;d.latchRequest=&a;
    assert(d.deferPendingLatch(true,false) && d.latch.delay==150);
    const auto lateLatches=native_legacy_direct[3];
    d.vsyncPllAnchor=clockNow;d.latchCoarseWake=true;
    assert(d.deferPendingLatch(true,true) && d.deferPendingLatch(true,true));
    assert(d.shownSlot==0 && d.pendingSlot==1 && d.latchRequest==&a && d.latch.delay==1000);
    assert(native_legacy_direct[3]==lateLatches+1 && !d.vsyncPllAnchor && !d.latchCoarseWake);
    assert(!d.deferPendingLatch(false,true));
    assert(d.cancelSwapsAfterTimeout() && d.bootFlipPending && !d.latchRequest);
    assert(d.shownSlot==0 && d.pendingSlot==1 && d.stagedSlot==-1);
    assert(!d.directToBoot() && d.bootWrites==1 && !d.finishBootFlip());
    d.mdp[0]=0;
    assert(d.finishBootFlip() && d.directBoot && d.shownSlot==-1 && d.pendingSlot==-1);
    std::puts("PASS: actual display methods defer busy/unknown/slow fences, preserve targets and clear cancelled waits");
}
'''

with tempfile.TemporaryDirectory(prefix='gop-fence-wait-') as directory:
    root = Path(directory)
    (root / 'methods.inc').write_text('\n'.join(methods))
    (root / 'test.cpp').write_text(harness)
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++20', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                    '-I', str(Path(__file__).resolve().parents[1]),
                    str(root / 'test.cpp'), '-o', str(root / 'test')], check=True)
    subprocess.run([str(root / 'test')], check=True)
