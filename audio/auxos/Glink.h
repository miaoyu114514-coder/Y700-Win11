// SPDX-License-Identifier: BSD-2-Clause-Patent
// Same qcGLINK v1 ABI as out/y700-batt-auxos/Y700AuxBatt.c. No charger calls.
#pragma once
#include <stddef.h>
/* GUID_DEVINTERFACE_GLINK = {f9d15453-8335-434c-aa72-fcd925f135f3} */
static const GUID kGuidDevInterfaceGlink =
    { 0xf9d15453, 0x8335, 0x434c, { 0xaa, 0x72, 0xfc, 0xd9, 0x25, 0xf1, 0x35, 0xf3 } };

/* GUID_GLINK_API_INTERFACE = {dc424aec-4d0f-4a41-8ea6-b33f4ccadf28} */
static const GUID kGuidGlinkApiInterface =
    { 0xdc424aec, 0x4d0f, 0x4a41, { 0x8e, 0xa6, 0xb3, 0x3f, 0x4c, 0xca, 0xdf, 0x28 } };

/* ---- Qualcomm Windows qcglink8750.sys Kernel Interface (0xC0, v1) ---- */
typedef void *glink_handle_type;
typedef void *glink_link_handle_type;

typedef struct {
    const char *xport;
    const char *remote_ss;
    uint32_t    link_state; /* 0 = UP, 1 = DOWN */
    uint32_t    _pad;
} glink_link_info_type;

typedef void (*glink_link_state_notif_cb)(const glink_link_info_type *link_info, void *priv);

typedef struct {
    uint32_t                  version;       /* +0x00 = 1 */
    uint32_t                  _pad0;         /* +0x04 = 0 */
    const char               *xport;         /* +0x08 = "SMEM" */
    const char               *remote_ss;     /* +0x10 = "lpass" */
    glink_link_state_notif_cb link_notifier; /* +0x18 */
    glink_link_handle_type    handle;        /* +0x20 (OUT) */
} glink_link_id_type;

_Static_assert(sizeof(glink_link_id_type) == 0x28, "glink_link_id_type size");

typedef void (*glink_rx_notification_cb)(
    glink_handle_type handle,
    const void *priv,
    const void *pkt_priv,
    const void *ptr,
    size_t size,
    size_t intent_used);

typedef void (*glink_tx_notification_cb)(
    glink_handle_type handle,
    const void *priv,
    const void *pkt_priv,
    const void *ptr,
    size_t size);

typedef void (*glink_state_notification_cb)(
    glink_handle_type handle,
    const void *priv,
    uint32_t event); /* 0 = CONNECTED, 1 = LOCAL_DISCONNECTED, 2 = REMOTE_DISCONNECTED */

typedef BOOLEAN (*glink_notify_rx_intent_req_cb)(
    glink_handle_type handle,
    const void *priv,
    size_t req_size);

typedef void (*glink_notify_rx_intent_cb)(
    glink_handle_type handle,
    const void *priv,
    size_t size);

typedef void (*glink_notify_rx_sigs_cb)(
    glink_handle_type handle,
    const void *priv,
    uint32_t prev,
    uint32_t curr);

typedef void (*glink_notify_abort_cb)(
    glink_handle_type handle,
    const void *priv,
    const void *pkt_priv);

typedef struct {
    const char                   *transport;            /* +0x00 */
    const char                   *remote_ss;            /* +0x08 */
    const char                   *name;                 /* +0x10 */
    uint32_t                      options;              /* +0x18 */
    uint32_t                      _pad0;                /* +0x1C */
    const void                   *priv;                 /* +0x20 */
    glink_rx_notification_cb      notify_rx;            /* +0x28 */
    void                         *notify_rxv;           /* +0x30 */
    void                         *notify_rx_tracer_pkt; /* +0x38 */
    glink_tx_notification_cb      notify_tx_done;       /* +0x40 */
    glink_state_notification_cb   notify_state;         /* +0x48 */
    glink_notify_rx_intent_req_cb notify_rx_intent_req; /* +0x50 */
    glink_notify_rx_intent_cb     notify_rx_intent;     /* +0x58 */
    glink_notify_rx_sigs_cb       notify_rx_sigs;       /* +0x60 */
    glink_notify_abort_cb         notify_rx_abort;      /* +0x68 */
    glink_notify_abort_cb         notify_tx_abort;      /* +0x70 */
    uint64_t                      _reserved[2];         /* +0x78..+0x87 */
} glink_open_config_type;

_Static_assert(offsetof(glink_open_config_type, notify_tx_done) == 0x40, "notify_tx_done offset");
_Static_assert(offsetof(glink_open_config_type, notify_state) == 0x48, "notify_state offset");
_Static_assert(sizeof(glink_open_config_type) == 0x88, "glink_open_config_type size");

typedef struct {
    INTERFACE InterfaceHeader;                                                                /* +0x00..+0x1F */
    int (*GLinkRegisterLinkStateCb)(glink_link_id_type *link_id, void *priv);                 /* +0x20 */
    int (*GLinkDeregisterLinkStateCb)(glink_link_handle_type handle);                         /* +0x28 */
    int (*GLinkOpen)(const glink_open_config_type *cfg, glink_handle_type *handle);           /* +0x30 */
    int (*GLinkClose)(glink_handle_type handle);                                              /* +0x38 */
    int (*GLinkTx)(glink_handle_type handle, const void *pkt_priv, const void *data, size_t size, uint32_t options); /* +0x40 */
    void *GLinkTxV;                                                                           /* +0x48 */
    int (*GLinkQueueRxIntent)(glink_handle_type handle, const void *pkt_priv, size_t size);   /* +0x50 */
    int (*GLinkRxDone)(glink_handle_type handle, const void *ptr, BOOLEAN reuse);             /* +0x58 */
    void *Reserved[12];                                                                       /* +0x60..+0xBF */
} GLINK_API_INTERFACE;

_Static_assert(offsetof(GLINK_API_INTERFACE, GLinkRegisterLinkStateCb) == 0x20, "reg offset");
_Static_assert(offsetof(GLINK_API_INTERFACE, GLinkOpen) == 0x30, "open offset");
_Static_assert(offsetof(GLINK_API_INTERFACE, GLinkTx) == 0x40, "tx offset");
_Static_assert(offsetof(GLINK_API_INTERFACE, GLinkQueueRxIntent) == 0x50, "rxintent offset");
_Static_assert(offsetof(GLINK_API_INTERFACE, GLinkRxDone) == 0x58, "rxdone offset");
_Static_assert(sizeof(GLINK_API_INTERFACE) == 0xC0, "GLINK_API_INTERFACE size");

#define GLINK_TX_REQ_INTENT 1u

