/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Synchronous zero-overhead PresentDisplayOnly blitter for Y700Display KMDOD.
 * Replaces Microsoft SampleDisplay's worker-thread simulation with direct
 * synchronous BltBits copies into the write-combined UEFI GOP framebuffer.
 */
#include "BDD.hxx"

#pragma code_seg("PAGE")

BDD_HWBLT::BDD_HWBLT()
    : m_SourceId(0),
      m_DevExt(NULL),
      m_SynchExecution(TRUE),
      m_hPresentWorkerThread(NULL),
      m_pPresentWorkerThread(NULL)
{
    PAGED_CODE();
    KeInitializeEvent(&m_hThreadStartupEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&m_hThreadSuspendEvent, SynchronizationEvent, FALSE);
}

BDD_HWBLT::~BDD_HWBLT()
{
    PAGED_CODE();
}

void BDD_HWBLT::SetPresentWorkerThreadInfo(HANDLE hWorkerThread)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(hWorkerThread);
}

NTSTATUS BDD_HWBLT::ExecutePresentDisplayOnly(
    _In_ BYTE*             DstAddr,
    _In_ UINT              DstBitPerPixel,
    _In_ BYTE*             SrcAddr,
    _In_ UINT              SrcBytesPerPixel,
    _In_ LONG              SrcPitch,
    _In_ ULONG             NumMoves,
    _In_ D3DKMT_MOVE_RECT* Moves,
    _In_ ULONG             NumDirtyRects,
    _In_ RECT*             DirtyRect,
    _In_ D3DKMDT_VIDPN_PRESENT_PATH_ROTATION Rotation)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(SrcBytesPerPixel);

    if (!DstAddr || !SrcAddr || !m_DevExt) {
        return STATUS_INVALID_PARAMETER;
    }

    const CURRENT_BDD_MODE* pModeCur = m_DevExt->GetCurrentMode(m_SourceId);
    if (!pModeCur) {
        return STATUS_INVALID_PARAMETER;
    }

    BLT_INFO DstBltInfo;
    DstBltInfo.pBits = DstAddr;
    DstBltInfo.Pitch = pModeCur->DispInfo.Pitch;
    DstBltInfo.BitsPerPel = DstBitPerPixel;
    DstBltInfo.Offset.x = 0;
    DstBltInfo.Offset.y = 0;
    DstBltInfo.Rotation = Rotation;
    DstBltInfo.Width = pModeCur->DispInfo.Width;
    DstBltInfo.Height = pModeCur->DispInfo.Height;

    BLT_INFO SrcBltInfo;
    SrcBltInfo.pBits = SrcAddr;
    SrcBltInfo.Pitch = (UINT)SrcPitch;
    SrcBltInfo.BitsPerPel = 32;
    SrcBltInfo.Offset.x = 0;
    SrcBltInfo.Offset.y = 0;
    SrcBltInfo.Rotation = D3DKMDT_VPPR_IDENTITY;
    if (Rotation == D3DKMDT_VPPR_ROTATE90 || Rotation == D3DKMDT_VPPR_ROTATE270) {
        SrcBltInfo.Width = DstBltInfo.Height;
        SrcBltInfo.Height = DstBltInfo.Width;
    } else {
        SrcBltInfo.Width = DstBltInfo.Width;
        SrcBltInfo.Height = DstBltInfo.Height;
    }

    auto ClampAndBlt = [&](const RECT& inRect) {
        RECT r = inRect;
        if (r.left < 0) r.left = 0;
        if (r.top < 0) r.top = 0;
        if (r.right > (LONG)SrcBltInfo.Width) r.right = (LONG)SrcBltInfo.Width;
        if (r.bottom > (LONG)SrcBltInfo.Height) r.bottom = (LONG)SrcBltInfo.Height;
        if (r.left < r.right && r.top < r.bottom) {
            BltBits(&DstBltInfo, &SrcBltInfo, 1, &r);
        }
    };

    NTSTATUS st = STATUS_SUCCESS;
    __try {
        for (ULONG i = 0; i < NumMoves; ++i) {
            ClampAndBlt(Moves[i].DestRect);
        }
        for (ULONG i = 0; i < NumDirtyRects; ++i) {
            ClampAndBlt(DirtyRect[i]);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        st = GetExceptionCode();
    }

    return st;
}
