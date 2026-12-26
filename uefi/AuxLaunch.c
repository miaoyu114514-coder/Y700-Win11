/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Raw ARM64 Linux-Image bootloader for AuxiliaryOS from Mu UEFI (UniXNU).
 * Bypasses DxeCore PeCoffLoader / MemoryProtection entirely by loading the
 * raw Image, DTB, and initrd into physical memory, patching initrd start/end
 * in the DTB, calling ExitBootServices(), disabling MMU/caches, and branching
 * directly to kernel_base + 0x3000 with x0 = dtb_phys.
 */
#include <Uefi.h>
#include <Guid/FileInfo.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>

static EFI_GUID gLoadedGuid   = EFI_LOADED_IMAGE_PROTOCOL_GUID;
static EFI_GUID gFsGuid       = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
static EFI_GUID gFileInfoGuid = EFI_FILE_INFO_ID;

static VOID say(EFI_SYSTEM_TABLE *st, CONST CHAR16 *s) {
    if (st && st->ConOut) st->ConOut->OutputString(st->ConOut, (CHAR16 *)s);
}

static VOID say_hex(EFI_SYSTEM_TABLE *st, UINT64 v) {
    CHAR16 buf[20];
    static CONST CHAR16 hex[] = L"0123456789ABCDEF";
    buf[0] = L'0'; buf[1] = L'x';
    for (int i = 0; i < 16; ++i) buf[2 + i] = hex[(v >> ((15 - i) * 4)) & 0xF];
    buf[18] = L'\0';
    say(st, buf);
}

static EFI_STATUS load_file_pages(
    EFI_BOOT_SERVICES *bs,
    EFI_FILE_PROTOCOL *root,
    CONST CHAR16 *path,
    UINTN alignBytes,
    EFI_PHYSICAL_ADDRESS *outAddr,
    UINTN *outSize)
{
    EFI_FILE_PROTOCOL *f = NULL;
    EFI_STATUS rc = root->Open(root, &f, (CHAR16 *)path, EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR(rc)) return rc;

    UINT8 infoBuf[512];
    UINTN infoSz = sizeof(infoBuf);
    rc = f->GetInfo(f, &gFileInfoGuid, &infoSz, infoBuf);
    if (EFI_ERROR(rc)) { f->Close(f); return rc; }

    UINTN fileSz = (UINTN)((EFI_FILE_INFO *)infoBuf)->FileSize;
    UINTN extra  = (alignBytes > 4096) ? alignBytes : 0;
    UINTN pages  = (fileSz + extra + 4095) / 4096;

    EFI_PHYSICAL_ADDRESS rawAddr = 0;
    rc = bs->AllocatePages(AllocateAnyPages, EfiLoaderData, pages, &rawAddr);
    if (EFI_ERROR(rc)) { f->Close(f); return rc; }

    EFI_PHYSICAL_ADDRESS aligned = rawAddr;
    if (alignBytes > 4096) {
        aligned = (rawAddr + alignBytes - 1) & ~(UINT64)(alignBytes - 1);
    }

    UINTN readSz = fileSz;
    rc = f->Read(f, &readSz, (VOID *)(UINTN)aligned);
    f->Close(f);
    if (EFI_ERROR(rc) || readSz != fileSz) return EFI_ERROR(rc) ? rc : EFI_COMPROMISED_DATA;

    *outAddr = aligned;
    *outSize = fileSz;
    return EFI_SUCCESS;
}

static VOID store_be64(UINT8 *p, UINT64 v) {
    p[0] = (UINT8)(v >> 56); p[1] = (UINT8)(v >> 48);
    p[2] = (UINT8)(v >> 40); p[3] = (UINT8)(v >> 32);
    p[4] = (UINT8)(v >> 24); p[5] = (UINT8)(v >> 16);
    p[6] = (UINT8)(v >> 8);  p[7] = (UINT8)(v);
}

static BOOLEAN patch_u64_be(UINT8 *buf, UINTN len, UINT64 magic, UINT64 val) {
    UINT8 pat[8];
    store_be64(pat, magic);
    for (UINTN i = 0; i + 8 <= len; i += 4) {
        BOOLEAN eq = TRUE;
        for (UINTN j = 0; j < 8; ++j) {
            if (buf[i + j] != pat[j]) { eq = FALSE; break; }
        }
        if (eq) {
            store_be64(buf + i, val);
            return TRUE;
        }
    }
    return FALSE;
}

static VOID clean_dcache_range(UINT64 base, UINT64 size) {
    UINT64 ctr = 0;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    UINT64 line = 4ULL << ((ctr >> 16) & 0xFU);
    if (line < 16) line = 64;
    UINT64 p = base & ~(line - 1ULL);
    UINT64 end = base + size;
    for (; p < end; p += line) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy\nisb" ::: "memory");
}

static VOID __attribute__((noreturn)) jump_auxos_raw(UINT64 entry, UINT64 dtb) {
    register UINT64 r_entry __asm__("x4") = entry;
    register UINT64 r_dtb   __asm__("x5") = dtb;
    __asm__ volatile(
        "msr daifset, #15\n"
        "mrs x9, CurrentEL\n"
        "cmp x9, #8\n"
        "b.eq 2f\n"
        /* EL1: disable MMU (M=bit0), D-cache (C=bit2), I-cache (I=bit12) */
        "mrs x10, sctlr_el1\n"
        "bic x10, x10, #(1 << 0)\n"
        "bic x10, x10, #(1 << 2)\n"
        "bic x10, x10, #(1 << 12)\n"
        "dsb sy\n"
        "msr sctlr_el1, x10\n"
        "isb\n"
        "b 3f\n"
        "2:\n"
        "mrs x10, sctlr_el2\n"
        "bic x10, x10, #(1 << 0)\n"
        "bic x10, x10, #(1 << 2)\n"
        "bic x10, x10, #(1 << 12)\n"
        "dsb sy\n"
        "msr sctlr_el2, x10\n"
        "isb\n"
        "3:\n"
        "ic iallu\n"
        "tlbi vmalle1\n"
        "dsb sy\n"
        "isb\n"
        "mov x0, x5\n"
        "mov x1, xzr\n"
        "mov x2, xzr\n"
        "mov x3, xzr\n"
        "br x4\n"
        :: "r"(r_entry), "r"(r_dtb) : "x0","x1","x2","x3","x9","x10","memory");
    for (;;) {}
}

EFI_STATUS EFIAPI EfiMain(EFI_HANDLE self, EFI_SYSTEM_TABLE *st) {
    EFI_BOOT_SERVICES *bs = st->BootServices;
    say(st, L"[Y700] AuxLaunch (Raw ARM64 Boot) starting...\r\n");

    EFI_LOADED_IMAGE_PROTOCOL *li = NULL;
    EFI_STATUS rc = bs->HandleProtocol(self, &gLoadedGuid, (VOID **)&li);
    if (EFI_ERROR(rc)) { say(st, L"LoadedImage err\r\n"); bs->Stall(3000000); return rc; }

    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = NULL;
    rc = bs->HandleProtocol(li->DeviceHandle, &gFsGuid, (VOID **)&fs);
    if (EFI_ERROR(rc)) { say(st, L"SimpleFS err\r\n"); bs->Stall(3000000); return rc; }

    EFI_FILE_PROTOCOL *root = NULL;
    rc = fs->OpenVolume(fs, &root);
    if (EFI_ERROR(rc)) { say(st, L"OpenVolume err\r\n"); bs->Stall(3000000); return rc; }

    EFI_PHYSICAL_ADDRESS kernAddr = 0, dtbAddr = 0, rdAddr = 0;
    UINTN kernSz = 0, dtbSz = 0, rdSz = 0;

    rc = load_file_pages(bs, root, L"\\EFI\\AuxOS\\AuxiliaryOS.efi", 0x200000, &kernAddr, &kernSz);
    if (EFI_ERROR(rc)) {
        say(st, L"[Y700] Load kernel failed: "); say_hex(st, rc); say(st, L"\r\n");
        bs->Stall(4000000); return rc;
    }
    rc = load_file_pages(bs, root, L"\\EFI\\AuxOS\\y700_auxos.dtb", 0x1000, &dtbAddr, &dtbSz);
    if (EFI_ERROR(rc)) {
        say(st, L"[Y700] Load dtb failed: "); say_hex(st, rc); say(st, L"\r\n");
        bs->Stall(4000000); return rc;
    }
    rc = load_file_pages(bs, root, L"\\EFI\\AuxOS\\ramdisk.cpio", 0x1000, &rdAddr, &rdSz);
    if (EFI_ERROR(rc)) {
        say(st, L"[Y700] Load ramdisk failed: "); say_hex(st, rc); say(st, L"\r\n");
        bs->Stall(4000000); return rc;
    }
    root->Close(root);

    BOOLEAN p1 = patch_u64_be((UINT8 *)(UINTN)dtbAddr, dtbSz, 0x1122334455667788ULL, rdAddr);
    BOOLEAN p2 = patch_u64_be((UINT8 *)(UINTN)dtbAddr, dtbSz, 0x8877665544332211ULL, rdAddr + rdSz);

    say(st, L"[Y700] Kernel="); say_hex(st, kernAddr);
    say(st, L" DTB="); say_hex(st, dtbAddr);
    say(st, L" RD="); say_hex(st, rdAddr);
    say(st, (p1 && p2) ? L" patch=OK\r\n" : L" patch=MISS\r\n");

    /* ExitBootServices retry loop */
    UINTN mapSz = 0, mapKey = 0, descSz = 0;
    UINT32 descVer = 0;
    EFI_MEMORY_DESCRIPTOR *map = NULL;
    for (int tries = 0; tries < 6; ++tries) {
        mapSz = 0;
        bs->GetMemoryMap(&mapSz, NULL, &mapKey, &descSz, &descVer);
        mapSz += descSz * 8;
        if (map) { bs->FreePool(map); map = NULL; }
        rc = bs->AllocatePool(EfiLoaderData, mapSz, (VOID **)&map);
        if (EFI_ERROR(rc)) return rc;
        rc = bs->GetMemoryMap(&mapSz, map, &mapKey, &descSz, &descVer);
        if (EFI_ERROR(rc)) continue;
        rc = bs->ExitBootServices(self, mapKey);
        if (!EFI_ERROR(rc)) break;
    }
    if (EFI_ERROR(rc)) {
        say(st, L"[Y700] ExitBootServices failed: "); say_hex(st, rc); say(st, L"\r\n");
        bs->Stall(4000000); return rc;
    }

    /* Clean all loaded payloads to Point of Coherency before disabling MMU */
    clean_dcache_range(kernAddr, kernSz);
    clean_dcache_range(dtbAddr, dtbSz);
    clean_dcache_range(rdAddr, rdSz);

    /* Branch directly to AuxiliaryOS raw ARM64 _start (kernAddr + 0x3000) with x0 = dtbAddr */
    jump_auxos_raw(kernAddr + 0x3000ULL, dtbAddr);
}
