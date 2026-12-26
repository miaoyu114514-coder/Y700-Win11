/* SPDX-License-Identifier: BSD-2-Clause-Patent */
typedef struct {volatile LONG level[2],muted[2];} Controls;
typedef struct {Controls *controls;} Element;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(Element,elementOf)
#define MIN_VOLUME (-96*65536L)
static NTSTATUS setMute(ACXMUTE e,ULONG ch,ULONG value){
    if(ch>1 && ch!=MAXULONG)return STATUS_INVALID_PARAMETER;
    Controls *c=elementOf(e)->controls;
    for(unsigned i=0;i<2;i++)if(ch==i||ch==MAXULONG)InterlockedExchange(&c->muted[i],!!value);
    return STATUS_SUCCESS;
}
static NTSTATUS getMute(ACXMUTE e,ULONG ch,ULONG *out){
    if(ch>1 && ch!=MAXULONG)return STATUS_INVALID_PARAMETER;
    *out=elementOf(e)->controls->muted[ch==1];return STATUS_SUCCESS;
}
static NTSTATUS setVolume(ACXVOLUME e,ULONG ch,LONG value,ACX_VOLUME_CURVE_TYPE curve,ULONGLONG duration){
    (void)curve;(void)duration;
    if(ch>1 && ch!=MAXULONG)return STATUS_INVALID_PARAMETER;
    if(value<MIN_VOLUME)value=MIN_VOLUME;
    if(value>0)value=0;
    Controls *c=elementOf(e)->controls;
    for(unsigned i=0;i<2;i++)if(ch==i||ch==MAXULONG)InterlockedExchange(&c->level[i],value);
    return STATUS_SUCCESS;
}
static NTSTATUS getVolume(ACXVOLUME e,ULONG ch,LONG *out){
    if(ch>1 && ch!=MAXULONG)return STATUS_INVALID_PARAMETER;
    *out=elementOf(e)->controls->level[ch==1];return STATUS_SUCCESS;
}
static NTSTATUS makeControls(ACXCIRCUIT c,Controls *values){
    WDF_OBJECT_ATTRIBUTES a;WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a,Element);a.ParentObject=c;
    ACX_VOLUME_CALLBACKS vc;ACX_VOLUME_CALLBACKS_INIT(&vc);
    vc.EvtAcxRampedVolumeAssignLevel=setVolume;vc.EvtAcxVolumeRetrieveLevel=getVolume;
    ACX_VOLUME_CONFIG v;ACX_VOLUME_CONFIG_INIT(&v);
    v.Callbacks=&vc;v.ChannelsCount=2;v.Minimum=MIN_VOLUME;v.Maximum=0;v.SteppingDelta=32768;
    v.Name=&KSAUDFNAME_VOLUME_CONTROL;
    ACXVOLUME volume;CHECK(AcxVolumeCreate(c,&a,&v,&volume));elementOf(volume)->controls=values;
    ACX_MUTE_CALLBACKS mc;ACX_MUTE_CALLBACKS_INIT(&mc);
    mc.EvtAcxMuteAssignState=setMute;mc.EvtAcxMuteRetrieveState=getMute;
    ACX_MUTE_CONFIG m;ACX_MUTE_CONFIG_INIT(&m);m.ChannelsCount=2;m.Name=&KSAUDFNAME_WAVE_MUTE;m.Callbacks=&mc;
    ACXMUTE mute;CHECK(AcxMuteCreate(c,&a,&m,&mute));elementOf(mute)->controls=values;
    ACXELEMENT list[]={(ACXELEMENT)volume,(ACXELEMENT)mute};return AcxCircuitAddElements(c,list,2);
}
