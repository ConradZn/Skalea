//
//  kern_plugin.hpp
//  Skalea
//
//  Native Fractional HiDPI display mode injector for CoreDisplay / WindowServer
//  without 2x supersampling or Pipe Scaler upscaling (macOS 26 Tahoe).
//

#pragma once

#include <Headers/kern_patcher.hpp>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <kern/thread_call.h>
#include <sys/vnode.h>

class __attribute__((visibility("hidden"))) SkaleaPlugin {
public:
	static constexpr size_t VerifyScratchSize = 0x10000ULL;

	struct SkaleaVnopVerifyArgs {
		void *a_desc;
		vnode_t a_vp;
		int64_t a_foffset;
		uint8_t *a_buf;
		size_t a_bufsize;
		size_t *a_verifyblksize;
		void **a_verify_ctxp;
		uint32_t a_flags;
		void *a_context;
		void *a_verifykind;
	};

	void init();
	void setServiceInstance(IOService *service);
	void publishTelemetry();

	static constexpr size_t MaxSequoiaPatches = 512;
	static constexpr size_t MaxWiredChunks = 128;

private:
	static constexpr size_t ScVnodeCacheSize = 16;
	static constexpr size_t NonScVnodeCacheSize = 64;
	static constexpr uint64_t ChunkSize = 0x10000ULL;
	static constexpr uint32_t MaxWireAttempts = 30;

	struct VnodeCacheEntry {
		vnode_t vp {nullptr};
		uint32_t vid {0};
	};

	enum ChunkState : uint8_t {
		ChunkPending = 0,
		ChunkWired   = 1,
		ChunkDone    = 2
	};

	struct WiredChunk {
		vnode_t vp {nullptr};
		uint32_t vid {0};
		uint64_t offset {0};
		ChunkState state {ChunkPending};
		uint32_t attempts {0};
		void *upl {nullptr};
	};

	void onPatcherLoad(KernelPatcher &patcher);
	void onApfsLoad(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);
	bool checkOsBuild();
	bool isSharedCacheVnode(vnode_t vp);
	void enqueueWireChunk(vnode_t vp, uint64_t pageOffset);
	void processWireQueue();
	void publishSequoiaTelemetry();
	void releaseWiredChunks();

	static void onCsValidatePage(vnode_t vp, void *pager, uint64_t pageOffset,
	                             const void *data, int *validated, int *tainted, int *nx);
	static int onCsValidateRange(vnode_t vp, void *pager, uint64_t rangeOffset,
	                             const void *data, size_t size, unsigned *tainted);
	static int onApfsVnopVerify(SkaleaVnopVerifyArgs *ap);
	static int onSequoiaVnopVerify(SkaleaVnopVerifyArgs *ap);
	bool isStandaloneVnode(unsigned file, vnode_t vp);
	static void onSystemShutdown(uint32_t messageType, uint32_t reason);
	static void wireThreadCall(thread_call_param_t param0, thread_call_param_t param1);
	static bool isPatchedSafariWc(const uint8_t *page, uint64_t offset, vnode_t vp);
	static bool isPatchedSafariWcEdge(const uint8_t *page, uint64_t offset, vnode_t vp);
	static bool isPatchedSafariWcBorder(const uint8_t *page, uint64_t offset, vnode_t vp);
	static bool fixSafariWebCore(uint8_t *page, uint64_t offset, vnode_t vp);
	static bool fixSafariWebCoreEdgeTiles(uint8_t *page, uint64_t offset, vnode_t vp);
	static bool fixSafariWebCoreBorders(uint8_t *page, uint64_t offset, vnode_t vp);

	using CsValidatePageFn = void (*)(vnode_t, void *, uint64_t, const void *, int *, int *, int *);
	using CsValidateRangeFn = int (*)(vnode_t, void *, uint64_t, const void *, size_t, unsigned *);
	using ApfsVnopVerifyFn = int (*)(SkaleaVnopVerifyArgs *);
	using ShutdownFn = void (*)(uint32_t, uint32_t);
	using UbcGetObjectFn = void *(*)(vnode_t, int);
	using VmObjectIoplRequestFn = int (*)(void *object, uint64_t offset, uint32_t size,
	                                      void **uplPtr, void *pageList, uint32_t *count,
	                                      uint32_t cntrlFlags, int tag);

	mach_vm_address_t orgCsValidatePage {0};
	mach_vm_address_t orgCsValidateRange {0};
	mach_vm_address_t orgApfsVnopVerify {0};
	mach_vm_address_t orgSystemShutdown {0};
	const char *osVersionPtr {nullptr};
	UbcGetObjectFn ubcGetObject {nullptr};
	VmObjectIoplRequestFn vmObjectIoplRequest {nullptr};

	IOService *serviceInstance {nullptr};
	IOLock *wireLock {nullptr};
	IOLock *verifyLock {nullptr};
	IOSimpleLock *queueLock {nullptr};
	IOSimpleLock *vnodeCacheLock {nullptr};
	thread_call_t wireCall {nullptr};

	bool shuttingDown {false};
	bool betaOverride {false};
	bool hookedApfsVerify {false};
	int buildMatchState {0}; // 0 = unknown, 1 = matched, 2 = mismatched
	char matchedBuild[32] {};

	VnodeCacheEntry scVnodes[ScVnodeCacheSize] {};
	size_t scVnodeCount {0};
	VnodeCacheEntry nonScVnodes[NonScVnodeCacheSize] {};
	vnode_t finderVp {nullptr};
	uint32_t finderVid {0};
	vnode_t vncVp {nullptr};
	uint32_t vncVid {0};
	vnode_t ssaVp {nullptr};
	uint32_t ssaVid {0};
	vnode_t safariWcVp {nullptr};
	uint32_t safariWcVid {0};
	uint64_t safariWcPageOff {0};
	size_t safariWcCallOff {0};
	size_t safariWcCave1Off {0};
	size_t safariWcCave2Off {0};
	uint8_t safariWcOrigCave1[44] {};
	uint8_t safariWcOrigCave2[65] {};
	uint64_t safariWcEdgePageOff {0};
	size_t safariWcEdgeCallOff {0};
	size_t safariWcEdgeCaveOff {0};
	uint8_t safariWcEdgeOrigCave[90] {};
	uint64_t safariWcBorderPageOff {0};
	size_t safariWcBorderSiteOff {0};

	bool patchedZenButtons {false};
	bool patchedScreenShare {false};
	bool patchedDrawing {false};
	bool patchedButtonClip {false};
	bool patchedProgress {false};
	bool patchedCheckbox {false};
	bool patchedSectionMatch {false};
	bool patchedPocketDepth {false};
	bool patchedLiveResize {false};
	bool patchedFinderDrag {false};
	bool patchedFinderThumb {false};
	bool sequoiaStandalone[8] {}; // one per kStandaloneSites entry
	VnodeCacheEntry standaloneVnodes[3] {}; // last known vnode per StandaloneFile, under vnodeCacheLock
	bool patchedCrackAlign {false};
	bool patchedQlThumbScale {false};
	bool patchedAlloc {false};
	bool patchedCall {false};
	bool patchedCave {false};
	bool patchedIosurfDest {false};
	bool patchedMetalDest {false};
	bool patchedQcBackdrop {false};
	bool patchedQcLayerImg {false};
	bool patchedSlCaptureCopy {false};
	bool patchedQcRenderShapes {false};
	bool patchedQcPrepLayer {false};
	bool patchedQcLayerImgScale {false};
	bool patchedQcFilterRoi {false};
	bool patchedQcSetScale {false};
	bool patchedSlDrawMeshSize {false};
	bool patchedSlRenderAffine {false};
	bool patchedSlRender3D {false};
	bool patchedQcPrepRoiOpaque {false};
	bool patchedQcLayerCull {false};
	bool patchedQcBgSub {false};
	bool patchedQcAsyncFlush {false};
	bool patchedQcMaskEdge {false};
	bool patchedAkViewInteg {false};
	bool patchedAkWinAlign {false};
	bool patchedSlUpdDilate {false};
	bool patchedAkScrAlign {false};
	bool patchedCdScaleRgn {false};
	bool patchedCgScaleRgn {false};
	bool patchedAkWinPtInteg {false};
	bool patchedAkViewPtInteg {false};
	bool patchedAkSetFrame {false};
	bool patchedAkInitFrame {false};
	bool patchedSlMclOffset {false};
	bool patchedAkViewAlign {false};
	bool patchedCgXformRgn {false};
	bool patchedAkPocketSpan {false};
	bool patchedAkBaseline {false};
	bool patchedSuicRectSize {false};
	bool patchedSuiRectSize {false};
	bool patchedQcBlurAccel {false};
	bool patchedMpTiles {false};
	bool patchedMpHiDpi {false};
	bool patchedWcTiles {false};
	bool patchedTableColPos {false};
	bool patchedTableCellAlign {false};
	bool patchedSimpleImgAlign {false};
	bool patchedTableColFit {false};
	bool patchedCoordSpace {false};
	bool patchedCellImgRect {false};
	bool patchedBtnVAdj {false};
	bool patchedBtnCellSz {false};
	bool patchedSuicCgDraw {false};
	bool patchedSuicRbDraw {false};
	bool patchedCdFadeSettle {false};
	bool patchedSafariTiles {false};
	bool patchedSafariEdgeTiles {false};
	bool patchedSafariBorders {false};
	bool patchedWcBordersTopBot {false};
	bool patchedWcBordersLeftRight {false};
	bool patchedWcEdgeTiles {false};

	bool sequoiaApplied[MaxSequoiaPatches] {};

	WiredChunk chunks[MaxWiredChunks] {};
	size_t chunkCount {0};
	uint32_t wiredCount {0};
	uint8_t readScratch[ChunkSize] {};
	uint8_t verifyScratch[VerifyScratchSize] {};
};

extern __attribute__((visibility("hidden"))) SkaleaPlugin skaleaPlugin;
