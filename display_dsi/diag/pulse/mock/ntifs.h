/* Host-only subset for the WDM entry-point tests. Never included in the ARM64 build. */
#pragma once
#ifdef _WIN32
#error Do not include the mock on Windows
#endif
#include <stddef.h>
#include <stdint.h>
#include <assert.h>
#include <string.h>
#include <stdbool.h>
#include <stdio.h>
#include <sys/mman.h>
typedef uint32_t ULONG, ACCESS_MASK;
typedef unsigned char UCHAR;
typedef uint64_t ULONG64;
typedef int64_t LONGLONG;
typedef wchar_t WCHAR;
typedef const WCHAR *PCWSTR;
typedef void VOID, *PVOID, *HANDLE, **PHANDLE;
typedef int NTSTATUS;
typedef struct { LONGLONG QuadPart; } LARGE_INTEGER, PHYSICAL_ADDRESS;
typedef struct { PCWSTR Buffer; } UNICODE_STRING, *PUNICODE_STRING;
typedef const UNICODE_STRING *PCUNICODE_STRING;
typedef struct { PCWSTR name; HANDLE parent; } OBJECT_ATTRIBUTES;
typedef struct { ULONG title, Type, DataLength; UCHAR Data[1]; } KEY_VALUE_PARTIAL_INFORMATION, *PKEY_VALUE_PARTIAL_INFORMATION;
typedef struct Driver { void (*DriverUnload)(struct Driver *); } DRIVER_OBJECT, *PDRIVER_OBJECT;
typedef NTSTATUS DRIVER_INITIALIZE(PDRIVER_OBJECT, PUNICODE_STRING);
typedef VOID DRIVER_UNLOAD(PDRIVER_OBJECT);
#define C_ASSERT(x) _Static_assert(x, #x)
#define FIELD_OFFSET(t,f) offsetof(t,f)
#define RTL_NUMBER_OF(x) (sizeof(x)/sizeof((x)[0]))
#define UNREFERENCED_PARAMETER(x) (void)(x)
#define PAGE_READONLY 2
#define PAGE_NOCACHE 512
#define FALSE 0
#define KernelMode 0
#define NT_SUCCESS(x) ((x)>=0)
#define STATUS_SUCCESS 0
#define STATUS_INVALID_DEVICE_STATE -1
#define STATUS_ACCESS_DENIED -2
#define STATUS_DEVICE_NOT_READY -3
#define STATUS_INSUFFICIENT_RESOURCES -4
#define STATUS_DEVICE_DATA_ERROR -5
#define STATUS_DEVICE_CONFIGURATION_ERROR -6
#define STATUS_NOT_SUPPORTED -7
#define STATUS_UNSUCCESSFUL -8
#define PASSIVE_LEVEL 0
#define REG_DWORD 4
#define REG_QWORD 11
#define REG_SZ 1
#define REG_BINARY 3
#define KEY_QUERY_VALUE 1
#define KEY_SET_VALUE 2
#define KEY_ENUMERATE_SUB_KEYS 8
#define KeyValuePartialInformation 2
#define RtlInitUnicodeString(u,s) ((u)->Buffer=(s))
#define RtlCopyMemory memcpy
#define RtlCompareMemory(x,y,s) (memcmp(x,y,s)==0?(s):0u)
static PCWSTR mockName(PCUNICODE_STRING n){return n?n->Buffer:NULL;}
#define InitializeObjectAttributes(a,n,attr,p,sd) do{(a)->name=mockName(n);(a)->parent=(p);}while(0)
static NTSTATUS ZwOpenKey(PHANDLE, ACCESS_MASK, OBJECT_ATTRIBUTES *);
static NTSTATUS ZwQueryValueKey(HANDLE, PUNICODE_STRING, int, PVOID, ULONG, ULONG *);
static NTSTATUS ZwDeleteValueKey(HANDLE, PUNICODE_STRING);
static NTSTATUS ZwSetValueKey(HANDLE, PUNICODE_STRING, int, int, PVOID, ULONG);
static void ZwClose(HANDLE);
static int KeGetCurrentIrql(void);
static void KeQuerySystemTimePrecise(LARGE_INTEGER *);
static LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER *);

static void *MmMapIoSpaceEx(PHYSICAL_ADDRESS, size_t, ULONG);
static void MmUnmapIoSpace(PVOID, size_t);
static ULONG READ_REGISTER_ULONG(volatile ULONG *);
typedef void KSTART_ROUTINE(PVOID);
typedef struct { int signaled; } KEVENT;
typedef struct { int set; } Timer;
typedef Timer *PEX_TIMER;
#define TRUE 1
#define STATUS_OBJECT_NAME_NOT_FOUND (-11)
#define STATUS_BUFFER_OVERFLOW (-12)
#define STATUS_IO_TIMEOUT (-13)
#define STATUS_WAIT_0 0
#define STATUS_TIMEOUT 258
#define EX_TIMER_HIGH_RESOLUTION 4
#define POOL_FLAG_NON_PAGED 64
#define WaitAny 1
#define SYNCHRONIZE 0x100000
#define Executive 0
#define IO_NO_INCREMENT 0
#define NotificationEvent 0
static PEX_TIMER ExAllocateTimer(PVOID cb,PVOID ctx,ULONG flags);
static int ExSetTimer(PEX_TIMER,LONGLONG,LONGLONG,PVOID);
static int ExDeleteTimer(PEX_TIMER,int,int,PVOID);
static NTSTATUS KeWaitForMultipleObjects(ULONG,PVOID*,int,int,int,int,LARGE_INTEGER*,PVOID);
static void KeSetEvent(KEVENT *,int,int);
static void KeInitializeEvent(KEVENT*,int,int);
static NTSTATUS PsCreateSystemThread(PHANDLE,ULONG,OBJECT_ATTRIBUTES*,PVOID,PVOID,KSTART_ROUTINE*,PVOID);
static void PsTerminateSystemThread(NTSTATUS);
static NTSTATUS ZwWaitForSingleObject(HANDLE,int,PVOID);
static PVOID ExAllocatePool2(ULONG,ULONG,ULONG);
static void ExFreePoolWithTag(PVOID,ULONG);
