#include "noware_hv.h"

#define EPT_READ          (1ULL << 0)
#define EPT_WRITE         (1ULL << 1)
#define EPT_EXEC          (1ULL << 2)
#define EPT_MEMTYPE_WB    (6ULL << 3)
#define EPT_ADDR_MASK     0x000FFFFFFFFFF000ULL

static PVOID NwAllocEptPage(NW_VM* vm, ULONG64* out_pa) {
    PHYSICAL_ADDRESS low = { 0 };
    PHYSICAL_ADDRESS high;
    PHYSICAL_ADDRESS align = { 0 };
    high.QuadPart = -1LL;

    PVOID va = MmAllocateContiguousMemorySpecifyCache(PAGE_SIZE, low, high, align, MmCached);
    if (!va) return NULL;
    RtlZeroMemory(va, PAGE_SIZE);

    NW_EPT_PAGE* rec = (NW_EPT_PAGE*)NwAllocZeroedNonPaged(sizeof(NW_EPT_PAGE), NW_POOL_TAG);
    if (!rec) {
        MmFreeContiguousMemory(va);
        return NULL;
    }
    PHYSICAL_ADDRESS pa = MmGetPhysicalAddress(va);
    rec->va = va;
    rec->pa = (ULONG64)pa.QuadPart;
    InsertTailList(&vm->ept_pages, &rec->list);
    *out_pa = rec->pa;
    return va;
}

static ULONG64* NwFindVaForPa(NW_VM* vm, ULONG64 pa) {
    PLIST_ENTRY e = vm->ept_pages.Flink;
    while (e != &vm->ept_pages) {
        NW_EPT_PAGE* rec = CONTAINING_RECORD(e, NW_EPT_PAGE, list);
        if (rec->pa == pa) return (ULONG64*)rec->va;
        e = e->Flink;
    }
    return NULL;
}

static NTSTATUS NwEptMapPage(NW_VM* vm, ULONG64 gpa, ULONG64 hpa, BOOLEAN readonly) {
    ULONG64* pml4 = (ULONG64*)vm->ept_pml4_va;
    ULONG32 i4 = (ULONG32)((gpa >> 39) & 0x1FF);
    ULONG32 i3 = (ULONG32)((gpa >> 30) & 0x1FF);
    ULONG32 i2 = (ULONG32)((gpa >> 21) & 0x1FF);
    ULONG32 i1 = (ULONG32)((gpa >> 12) & 0x1FF);

    ULONG64* pdpt = NULL;
    if ((pml4[i4] & EPT_READ) == 0) {
        ULONG64 pa = 0;
        pdpt = (ULONG64*)NwAllocEptPage(vm, &pa);
        if (!pdpt) return STATUS_INSUFFICIENT_RESOURCES;
        pml4[i4] = (pa & EPT_ADDR_MASK) | EPT_READ | EPT_WRITE | EPT_EXEC;
    } else {
        pdpt = NwFindVaForPa(vm, pml4[i4] & EPT_ADDR_MASK);
        if (!pdpt) return STATUS_INTERNAL_ERROR;
    }

    ULONG64* pd = NULL;
    if ((pdpt[i3] & EPT_READ) == 0) {
        ULONG64 pa = 0;
        pd = (ULONG64*)NwAllocEptPage(vm, &pa);
        if (!pd) return STATUS_INSUFFICIENT_RESOURCES;
        pdpt[i3] = (pa & EPT_ADDR_MASK) | EPT_READ | EPT_WRITE | EPT_EXEC;
    } else {
        pd = NwFindVaForPa(vm, pdpt[i3] & EPT_ADDR_MASK);
        if (!pd) return STATUS_INTERNAL_ERROR;
    }

    ULONG64* pt = NULL;
    if ((pd[i2] & EPT_READ) == 0) {
        ULONG64 pa = 0;
        pt = (ULONG64*)NwAllocEptPage(vm, &pa);
        if (!pt) return STATUS_INSUFFICIENT_RESOURCES;
        pd[i2] = (pa & EPT_ADDR_MASK) | EPT_READ | EPT_WRITE | EPT_EXEC;
    } else {
        pt = NwFindVaForPa(vm, pd[i2] & EPT_ADDR_MASK);
        if (!pt) return STATUS_INTERNAL_ERROR;
    }

    ULONG64 perms = EPT_READ | EPT_EXEC | EPT_MEMTYPE_WB;
    if (!readonly) perms |= EPT_WRITE;
    pt[i1] = (hpa & EPT_ADDR_MASK) | perms;
    return STATUS_SUCCESS;
}

NTSTATUS NwEptInitVm(NW_VM* vm) {
    InitializeListHead(&vm->ept_pages);
    vm->ept_pml4_va = NwAllocEptPage(vm, &vm->ept_pml4_pa);
    if (!vm->ept_pml4_va) return STATUS_INSUFFICIENT_RESOURCES;
    /* EPTP: memory type WB (6) | page-walk length 4 (3 << 3) | PML4 PA */
    vm->eptp = (vm->ept_pml4_pa & EPT_ADDR_MASK) | (3ULL << 3) | 6ULL;
    return STATUS_SUCCESS;
}

static void NwUnlockSlot(NW_MEM_SLOT* slot) {
    if (slot->mdl) {
        MmUnlockPages(slot->mdl);
        IoFreeMdl(slot->mdl);
        slot->mdl = NULL;
    }
    slot->active = FALSE;
    slot->gpa = 0;
    slot->size = 0;
    slot->hva = 0;
}

void NwEptDestroyVm(NW_VM* vm) {
    for (ULONG32 i = 0; i < NW_MAX_MEM_SLOTS; ++i) {
        if (vm->slots[i].active) {
            NwUnlockSlot(&vm->slots[i]);
        }
    }
    while (!IsListEmpty(&vm->ept_pages)) {
        PLIST_ENTRY e = RemoveHeadList(&vm->ept_pages);
        NW_EPT_PAGE* rec = CONTAINING_RECORD(e, NW_EPT_PAGE, list);
        if (rec->va) MmFreeContiguousMemory(rec->va);
        ExFreePoolWithTag(rec, NW_POOL_TAG);
    }
    vm->ept_pml4_va = NULL;
    vm->ept_pml4_pa = 0;
    vm->eptp = 0;
}

NTSTATUS NwEptSetMemoryRegion(NW_VM* vm, const struct nw_memory_region* req) {
#if defined(__i386__)
    /* 32-bit clang cross-build: VM creation is runtime-gated off on
     * 32-bit hosts (see NwVmxGlobalInit), so this is unreachable; the
     * SEH-guarded MmProbeAndLockPages path below is x64/MSVC only
     * (clang i686 SEH table emission is broken in this toolchain). */
    (void)vm; (void)req;
    return STATUS_NOT_SUPPORTED;
#else
    if (req->slot >= NW_MAX_MEM_SLOTS) return STATUS_INVALID_PARAMETER;
    if ((req->guest_phys_addr & 0xFFFULL) != 0 || (req->memory_size & 0xFFFULL) != 0) {
        return STATUS_INVALID_PARAMETER;
    }
    if (req->memory_size > (2ULL * 1024 * 1024 * 1024)) {
        /* Cap single slot at 2GB for MDL safety; larger RAM uses multiple slots */
        return STATUS_INVALID_PARAMETER;
    }

    ExAcquireFastMutex(&vm->lock);

    NW_MEM_SLOT* slot = &vm->slots[req->slot];
    if (slot->active) {
        NwUnlockSlot(slot);
    }

    if (req->memory_size == 0) {
        ExReleaseFastMutex(&vm->lock);
        return STATUS_SUCCESS;
    }

    if (req->userspace_addr == 0 || (req->userspace_addr & 0xFFFULL) != 0) {
        ExReleaseFastMutex(&vm->lock);
        return STATUS_INVALID_PARAMETER;
    }

    BOOLEAN readonly = (req->flags & NW_MEM_READONLY) != 0;
    PMDL mdl = IoAllocateMdl((PVOID)(ULONG_PTR)req->userspace_addr, (ULONG)req->memory_size, FALSE, FALSE, NULL);
    if (!mdl) {
        ExReleaseFastMutex(&vm->lock);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    NTSTATUS status = STATUS_SUCCESS;
    __try {
        MmProbeAndLockPages(mdl, UserMode, readonly ? IoReadAccess : IoWriteAccess);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        status = GetExceptionCode();
    }

    if (!NT_SUCCESS(status)) {
        IoFreeMdl(mdl);
        ExReleaseFastMutex(&vm->lock);
        return status;
    }

    PPFN_NUMBER pfns = MmGetMdlPfnArray(mdl);
    ULONG64 num_pages = req->memory_size >> 12;
    for (ULONG64 i = 0; i < num_pages; ++i) {
        ULONG64 gpa = req->guest_phys_addr + (i << 12);
        ULONG64 hpa = ((ULONG64)pfns[i]) << 12;
        status = NwEptMapPage(vm, gpa, hpa, readonly);
        if (!NT_SUCCESS(status)) {
            MmUnlockPages(mdl);
            IoFreeMdl(mdl);
            ExReleaseFastMutex(&vm->lock);
            return status;
        }
    }

    slot->active = TRUE;
    slot->flags = req->flags;
    slot->gpa = req->guest_phys_addr;
    slot->size = req->memory_size;
    slot->hva = req->userspace_addr;
    slot->mdl = mdl;

    ExReleaseFastMutex(&vm->lock);
    return STATUS_SUCCESS;
#endif
}

BOOLEAN NwEptReadGuestBytes(NW_VM* vm, ULONG64 gpa, PVOID dst, ULONG32 len) {
    if (!dst || len == 0 || len > 16) return FALSE;
    for (ULONG32 i = 0; i < NW_MAX_MEM_SLOTS; ++i) {
        NW_MEM_SLOT* s = &vm->slots[i];
        if (!s->active || !s->mdl) continue;
        if (gpa >= s->gpa && (gpa + len) <= (s->gpa + s->size)) {
            PVOID sys_va = MmGetSystemAddressForMdlSafe(s->mdl, NormalPagePriority);
            if (!sys_va) return FALSE;
            RtlCopyMemory(dst, (PUCHAR)sys_va + (gpa - s->gpa), len);
            return TRUE;
        }
    }
    return FALSE;
}

BOOLEAN NwTranslateGvaToGpa(NW_VM* vm, ULONG64 cr0, ULONG64 cr3, ULONG64 cr4, ULONG64 efer, ULONG64 gva, ULONG64* out_gpa) {
    if (!out_gpa) return FALSE;
    /* Paging disabled -> GVA == GPA */
    if ((cr0 & (1ULL << 31)) == 0) {
        *out_gpa = gva;
        return TRUE;
    }

    /* 64-bit Long Mode 4-level paging */
    if (efer & (1ULL << 10)) {
        ULONG64 pml4_pa = cr3 & 0x000FFFFFFFFFF000ULL;
        ULONG64 pml4e = 0;
        if (!NwEptReadGuestBytes(vm, pml4_pa + (((gva >> 39) & 0x1FF) * 8), &pml4e, 8) || !(pml4e & 1)) return FALSE;

        ULONG64 pdpte = 0;
        if (!NwEptReadGuestBytes(vm, (pml4e & 0x000FFFFFFFFFF000ULL) + (((gva >> 30) & 0x1FF) * 8), &pdpte, 8) || !(pdpte & 1)) return FALSE;
        if (pdpte & 0x80) { /* 1 GB huge page */
            *out_gpa = (pdpte & 0x000FFFFFC0000000ULL) | (gva & 0x3FFFFFFFULL);
            return TRUE;
        }

        ULONG64 pde = 0;
        if (!NwEptReadGuestBytes(vm, (pdpte & 0x000FFFFFFFFFF000ULL) + (((gva >> 21) & 0x1FF) * 8), &pde, 8) || !(pde & 1)) return FALSE;
        if (pde & 0x80) { /* 2 MB huge page */
            *out_gpa = (pde & 0x000FFFFFFFE00000ULL) | (gva & 0x1FFFFFULL);
            return TRUE;
        }

        ULONG64 pte = 0;
        if (!NwEptReadGuestBytes(vm, (pde & 0x000FFFFFFFFFF000ULL) + (((gva >> 12) & 0x1FF) * 8), &pte, 8) || !(pte & 1)) return FALSE;
        *out_gpa = (pte & 0x000FFFFFFFFFF000ULL) | (gva & 0xFFFULL);
        return TRUE;
    }

    /* 32-bit PAE paging */
    if (cr4 & (1ULL << 5)) {
        ULONG64 pdpt_pa = cr3 & 0xFFFFFFE0ULL;
        ULONG64 pdpte = 0;
        if (!NwEptReadGuestBytes(vm, pdpt_pa + (((gva >> 30) & 3) * 8), &pdpte, 8) || !(pdpte & 1)) return FALSE;

        ULONG64 pde = 0;
        if (!NwEptReadGuestBytes(vm, (pdpte & 0x000FFFFFFFFFF000ULL) + (((gva >> 21) & 0x1FF) * 8), &pde, 8) || !(pde & 1)) return FALSE;
        if (pde & 0x80) {
            *out_gpa = (pde & 0x000FFFFFFFE00000ULL) | (gva & 0x1FFFFFULL);
            return TRUE;
        }

        ULONG64 pte = 0;
        if (!NwEptReadGuestBytes(vm, (pde & 0x000FFFFFFFFFF000ULL) + (((gva >> 12) & 0x1FF) * 8), &pte, 8) || !(pte & 1)) return FALSE;
        *out_gpa = (pte & 0x000FFFFFFFFFF000ULL) | (gva & 0xFFFULL);
        return TRUE;
    }

    /* Legacy 32-bit 2-level paging */
    ULONG32 pd_pa = (ULONG32)(cr3 & 0xFFFFF000u);
    ULONG32 pde = 0;
    if (!NwEptReadGuestBytes(vm, pd_pa + (((gva >> 22) & 0x3FF) * 4), &pde, 4) || !(pde & 1)) return FALSE;
    if ((cr4 & 0x10) && (pde & 0x80)) { /* 4 MB page */
        *out_gpa = (pde & 0xFFC00000u) | (gva & 0x3FFFFFu);
        return TRUE;
    }
    ULONG32 pte = 0;
    if (!NwEptReadGuestBytes(vm, (pde & 0xFFFFF000u) + (((gva >> 12) & 0x3FF) * 4), &pte, 4) || !(pte & 1)) return FALSE;
    *out_gpa = (pte & 0xFFFFF000u) | (gva & 0xFFFu);
    return TRUE;
}
