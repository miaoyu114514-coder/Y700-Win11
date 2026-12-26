/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * The lock serializes lamp, manual switch and display transitions.
 * No I2C from the power callback. Saved brightness belongs to the existing
 * switchLamp transaction; never synthesize a restore level for an unknown zero.
 */
static ULONGLONG NowMs(void) { return KeQueryInterruptTime()/10000; }

static void ArmRestoreLocked(AUX_BRIGHT_CTX *c, unsigned ms) {
    c->RestoreDue=NowMs()+ms;
    WdfTimerStart(c->RestoreTimer,WDF_REL_TIMEOUT_IN_MS(ms+10));
}

static unsigned RestoreLocked(AUX_BRIGHT_CTX *c) {
    if(!c->blank.blank)return Y_OK;
    unsigned rc=OperateHwLocked(c,3,0);
    if(!c->blank.blank){
        c->LastHw=(UINT16)c->blank.saved;
        c->HasSynced=TRUE;
        c->RestoreDue=0;
        c->SystemBlank=FALSE;
    }else if(c->RestoreTries<6){
        ++c->RestoreTries;
        ArmRestoreLocked(c,300);
    }else{
        c->RestoreDue=0;
    }
    return rc;
}

static void DisplayLocked(AUX_BRIGHT_CTX *c, unsigned state) {
    if(!c->Active || state>2)return;
    BOOLEAN on=(state!=0);
    if(on)c->SeenOn=TRUE;
    if(c->DisplayOn==on)return;
    c->DisplayOn=on;
    ++c->Generation;
    c->HasSynced=FALSE;
    c->OffAttempts=0;
    if(!on){
        // If already blanked with the key, transfer the existing save to
        // the OS off/on cycle. Never save the already-zero hardware level.
        if(c->blank.blank)c->SystemBlank=TRUE;
        c->RestoreDue=0;
        ++c->OffEvents;
    }else{
        ++c->OnEvents;
        if(c->SystemBlank && c->blank.blank){
            c->RestoreTries=0;
            ArmRestoreLocked(c,300);
        }
    }
}

static void EnterLocked(AUX_BRIGHT_CTX *c) {
    ++c->Generation;
    c->Active=TRUE;
    c->DisplayOn=TRUE;
    c->HasSynced=FALSE;
    c->OffAttempts=0;
    // May be cancelled by an initial OFF callback during registration.
    // If the subscription fails, don't strand the lamp in darkness.
    if(c->blank.blank){
        c->RestoreTries=0;
        c->SystemBlank=TRUE;
        ArmRestoreLocked(c,300);
    }
}

static void ExitLocked(AUX_BRIGHT_CTX *c, BOOLEAN final) {
    // In S0 idle preserve owned blanking across Dx; during actual removal
    // or shutdown hand the device back with the pre-blank level restored.
    if(c->blank.blank && (final || !c->SystemBlank))
        c->Diag.result=RestoreLocked(c);
    c->Active=FALSE;
    c->RestoreDue=0;
    ++c->Generation;
}

static VOID RestoreTimeout(WDFTIMER timer){
    AUX_BRIGHT_CTX *c=AuxBrightGetCtx((WDFDEVICE)WdfTimerGetParentObject(timer));
    BOOLEAN sync=FALSE;
    WdfWaitLockAcquire(c->HwLock,NULL);
    if(c->Active && c->DisplayOn && c->blank.blank && c->RestoreDue){
        ULONGLONG now=NowMs();
        if(now<c->RestoreDue){
            WdfTimerStart(c->RestoreTimer,WDF_REL_TIMEOUT_IN_MS((ULONG)(c->RestoreDue-now)+10));
        }else{
            c->Diag.result=RestoreLocked(c);
            if(!c->blank.blank)sync=TRUE;
        }
    }
    WdfWaitLockRelease(c->HwLock);
    if(sync)WdfWorkItemEnqueue(c->SyncWork);
}

static void BlankSystemLocked(AUX_BRIGHT_CTX *c) {
    if(!c->Active || c->DisplayOn || !c->SeenOn || c->blank.blank || c->OffAttempts>=3)return;
    ++c->OffAttempts;
    c->Diag.version=Y_VERSION;
    c->Diag.result=OperateHwLocked(c,2,0);
    c->SystemBlank=c->blank.blank!=0;
    if(c->Diag.result==Y_OK)++c->Diag.good;
    else{
        ++c->Diag.bad;
        if(!c->SystemBlank && c->OffAttempts<3 && c->Diag.result!=Y_DARK && c->Diag.result!=Y_ID)
            WdfTimerStart(c->RetryTimer,WDF_REL_TIMEOUT_IN_MS(50));
    }
}

static void SyncHardwareNow(AUX_BRIGHT_CTX *c) {
    WdfWaitLockAcquire(c->HwLock,NULL);
    if(!c->Active || !c->DisplayOn || c->SystemBlank){
        if(!c->DisplayOn)BlankSystemLocked(c);
        WdfWaitLockRelease(c->HwLock);
        return;
    }
    ULONG gen=c->Generation;
    WdfWaitLockRelease(c->HwLock);
    UCHAR pct=0;
    BOOLEAN valid=QueryInternalMonitorPercent(&pct);
    WdfWaitLockAcquire(c->HwLock,NULL);
    // WMI can block across an entire sleep/wake. Discard stale samples.
    if(!c->Active || !c->DisplayOn || c->SystemBlank || gen!=c->Generation)goto done;
    if(!valid || pct>100){
        if(InterlockedDecrement(&c->RetryLeft)>=0)
            WdfTimerStart(c->RetryTimer,WDF_REL_TIMEOUT_IN_MS(500));
        goto done;
    }
    if(c->blank.blank && c->CurrentPct!=pct)(void)RestoreLocked(c);
    c->CurrentPct=pct;
    if(!c->blank.blank && (!c->HasSynced || c->LastHw!=kPctToHw[pct])){
        c->Diag.version=Y_VERSION;
        c->Diag.result=OperateHwLocked(c,1,kPctToHw[pct]);
        if(c->Diag.result==Y_OK){
            c->LastHw=kPctToHw[pct];
            c->HasSynced=TRUE;
            ++c->Diag.good;
        }else{
            ++c->Diag.bad;
            if(InterlockedDecrement(&c->RetryLeft)>=0)
                WdfTimerStart(c->RetryTimer,WDF_REL_TIMEOUT_IN_MS(200));
        }
    }
done:
    WdfWaitLockRelease(c->HwLock);
}
