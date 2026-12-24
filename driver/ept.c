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

static void NwEptUnmapPage(NW_VM* vm, ULONG64 gpa) {
    if (!vm->ept_pml4_va) return;
    ULONG64* pml4 = (ULONG64*)vm->ept_pml4_va;
    ULONG32 i4 = (ULONG32)((gpa >> 39) & 0x1FF);
    ULONG32 i3 = (ULONG32)((gpa >> 30) & 0x1FF);
    ULONG32 i2 = (ULONG32)((gpa >> 21) & 0x1FF);
    ULONG32 i1 = (ULONG32)((gpa >> 12) & 0x1FF);

    if ((pml4[i4] & EPT_READ) == 0) return;
    ULONG64* pdpt = NwFindVaForPa(vm, pml4[i4] & EPT_ADDR_MASK);
    if (!pdpt || (pdpt[i3] & EPT_READ) == 0) return;
    ULONG64* pd = NwFindVaForPa(vm, pdpt[i3] & EPT_ADDR_MASK);
    if (!pd || (pd[i2] & EPT_READ) == 0) return;
    ULONG64* pt = NwFindVaForPa(vm, pd[i2] & EPT_ADDR_MASK);
    if (!pt) return;
    pt[i1] = 0;
}

static void NwEptUnmapRange(NW_VM* vm, ULONG64 gpa, ULONG64 size) {
    ULONG64 num_pages = size >> 12;
    for (ULONG64 i = 0; i < num_pages; ++i) {
        NwEptUnmapPage(vm, gpa + (i << 12));
    }
}

NTSTATUS NwEptInitVm(NW_VM* vm) {
    InitializeListHead(&vm->ept_pages);
    vm->ept_pml4_va = NwAllocEptPage(vm, &vm->ept_pml4_pa);
    if (!vm->ept_pml4_va) return STATUS_INSUFFICIENT_RESOURCES;
    /* EPTP: memory type WB (6) | page-walk length 4 (3 << 3) | PML4 PA */
    vm->eptp = (vm->ept_pml4_pa & EPT_ADDR_MASK) | (3ULL << 3) | 6ULL;
    return STATUS_SUCCESS;
}

static void NwUnlockSlot(NW_VM* vm, NW_MEM_SLOT* slot) {
    ULONG64 old_gpa = 0, old_size = 0;
    PMDL old_mdl = NULL;
    KIRQL irql;

    KeAcquireSpinLock(&vm->slots_spinlock, &irql);
    if (slot->active) {
        old_gpa = slot->gpa;
        old_size = slot->size;
        old_mdl = slot->mdl;
        slot->active = FALSE;
        slot->gpa = 0;
        slot->size = 0;
        slot->hva = 0;
        slot->mdl = NULL;
        slot->sys_va = NULL;
    }
    KeReleaseSpinLock(&vm->slots_spinlock, irql);

    /* Clear stale EPT PTEs BEFORE unlocking physical pages so guest can never touch reclaimed host RAM */
    if (old_size > 0) {
        NwEptUnmapRange(vm, old_gpa, old_size);
    }
    if (old_mdl) {
        MmUnlockPages(old_mdl);
        IoFreeMdl(old_mdl);
    }
}

void NwEptDestroyVm(NW_VM* vm) {
    for (ULONG32 i = 0; i < NW_MAX_MEM_SLOTS; ++i) {
        if (vm->slots[i].active) {
            NwUnlockSlot(vm, &vm->slots[i]);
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
    if (req->guest_phys_addr > 0x000FFFFFFFFFFFFFULL ||
        req->memory_size > (0x000FFFFFFFFFFFFFULL - req->guest_phys_addr)) {
        return STATUS_INVALID_PARAMETER;
    }

    ExAcquireFastMutex(&vm->lock);

    NW_MEM_SLOT* slot = &vm->slots[req->slot];
    if (slot->active) {
        NwUnlockSlot(vm, slot);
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

    /* Pre-map system VA at PASSIVE_LEVEL so DISPATCH_LEVEL EPT reads never allocate PTEs */
    PVOID sys_va = MmGetSystemAddressForMdlSafe(mdl, NormalPagePriority);

    PPFN_NUMBER pfns = MmGetMdlPfnArray(mdl);
    ULONG64 num_pages = req->memory_size >> 12;
    for (ULONG64 i = 0; i < num_pages; ++i) {
        ULONG64 gpa = req->guest_phys_addr + (i << 12);
        ULONG64 hpa = ((ULONG64)pfns[i]) << 12;
        status = NwEptMapPage(vm, gpa, hpa, readonly);
        if (!NT_SUCCESS(status)) {
            /* Roll back any partially mapped EPT PTEs before unlocking pages */
            NwEptUnmapRange(vm, req->guest_phys_addr, i << 12);
            MmUnlockPages(mdl);
            IoFreeMdl(mdl);
            ExReleaseFastMutex(&vm->lock);
            return status;
        }
    }

    KIRQL irql;
    KeAcquireSpinLock(&vm->slots_spinlock, &irql);
    slot->flags = req->flags;
    slot->gpa = req->guest_phys_addr;
    slot->size = req->memory_size;
    slot->hva = req->userspace_addr;
    slot->mdl = mdl;
    slot->sys_va = sys_va;
    slot->active = TRUE;
    KeReleaseSpinLock(&vm->slots_spinlock, irql);

    ExReleaseFastMutex(&vm->lock);
    return STATUS_SUCCESS;
#endif
}

BOOLEAN NwEptReadGuestBytes(NW_VM* vm, ULONG64 gpa, PVOID dst, ULONG32 len) {
    if (!dst || len == 0 || len > PAGE_SIZE) return FALSE;
    BOOLEAN ok = FALSE;
    KIRQL irql;
    KeAcquireSpinLock(&vm->slots_spinlock, &irql);
    for (ULONG32 i = 0; i < NW_MAX_MEM_SLOTS; ++i) {
        NW_MEM_SLOT* s = &vm->slots[i];
        if (!s->active || !s->sys_va) continue;
        if (gpa >= s->gpa && (gpa - s->gpa) <= s->size && (ULONG64)len <= s->size - (gpa - s->gpa)) {
            RtlCopyMemory(dst, (PUCHAR)s->sys_va + (gpa - s->gpa), len);
            ok = TRUE;
            break;
        }
    }
    KeReleaseSpinLock(&vm->slots_spinlock, irql);
    return ok;
}

BOOLEAN NwEptWriteGuestBytes(NW_VM* vm, ULONG64 gpa, const VOID* src, ULONG32 len) {
    if (!src || len == 0 || len > PAGE_SIZE) return FALSE;
    BOOLEAN ok = FALSE;
    KIRQL irql;
    KeAcquireSpinLock(&vm->slots_spinlock, &irql);
    for (ULONG32 i = 0; i < NW_MAX_MEM_SLOTS; ++i) {
        NW_MEM_SLOT* s = &vm->slots[i];
        if (!s->active || !s->sys_va || (s->flags & NW_MEM_READONLY)) continue;
        if (gpa >= s->gpa && (gpa - s->gpa) <= s->size && (ULONG64)len <= s->size - (gpa - s->gpa)) {
            RtlCopyMemory((PUCHAR)s->sys_va + (gpa - s->gpa), src, len);
            ok = TRUE;
            break;
        }
    }
    KeReleaseSpinLock(&vm->slots_spinlock, irql);
    return ok;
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

/* =========================================================================
 * Shadow EPT (EPT02 = EPT12 merged with EPT01) for Nested VT-x L2 Guests
 * ========================================================================= */

BOOLEAN NwEptTranslateGpaToHpa(NW_VM* vm, ULONG64 gpa, ULONG64* out_hpa, ULONG64* out_perms) {
    if (!vm || !vm->ept_pml4_va || !out_hpa) return FALSE;
    ULONG64* pml4 = (ULONG64*)vm->ept_pml4_va;
    ULONG32 i4 = (ULONG32)((gpa >> 39) & 0x1FF);
    ULONG32 i3 = (ULONG32)((gpa >> 30) & 0x1FF);
    ULONG32 i2 = (ULONG32)((gpa >> 21) & 0x1FF);
    ULONG32 i1 = (ULONG32)((gpa >> 12) & 0x1FF);

    ULONG64 e4 = pml4[i4];
    if ((e4 & EPT_READ) == 0) return FALSE;
    ULONG64* pdpt = NwFindVaForPa(vm, e4 & EPT_ADDR_MASK);
    if (!pdpt) return FALSE;

    ULONG64 e3 = pdpt[i3];
    if ((e3 & EPT_READ) == 0) return FALSE;
    ULONG64* pd = NwFindVaForPa(vm, e3 & EPT_ADDR_MASK);
    if (!pd) return FALSE;

    ULONG64 e2 = pd[i2];
    if ((e2 & EPT_READ) == 0) return FALSE;
    ULONG64* pt = NwFindVaForPa(vm, e2 & EPT_ADDR_MASK);
    if (!pt) return FALSE;

    ULONG64 e1 = pt[i1];
    if ((e1 & 0x7ULL) == 0) return FALSE;
    *out_hpa = (e1 & EPT_ADDR_MASK) | (gpa & 0xFFFULL);
    if (out_perms) *out_perms = e1 & 0x7ULL;
    return TRUE;
}

NTSTATUS NwShadowEptInit(NW_NESTED_VMX* n) {
    if (!n) return STATUS_INVALID_PARAMETER;
    n->shadow_ept_pool_va = NULL;
    n->shadow_ept_pool_pa = 0;
    n->shadow_ept_pool_pages = 0;
    n->shadow_ept_pool_used = 0;
    n->shadow_eptp = 0;
    n->cached_ept12_ptr = 0;
    n->shadow_ept_active = FALSE;

#if defined(__i386__) || defined(_M_IX86)
    return STATUS_SUCCESS;
#else
    PHYSICAL_ADDRESS low = { 0 }, high, align = { 0 };
    high.QuadPart = -1LL;
    SIZE_T total_bytes = (SIZE_T)NW_SHADOW_EPT_POOL_PAGES * PAGE_SIZE;
    PVOID va = MmAllocateContiguousMemorySpecifyCache(total_bytes, low, high, align, MmCached);
    if (!va) return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(va, total_bytes);

    n->shadow_ept_pool_va = va;
    n->shadow_ept_pool_pa = (ULONG64)MmGetPhysicalAddress(va).QuadPart;
    n->shadow_ept_pool_pages = NW_SHADOW_EPT_POOL_PAGES;
    n->shadow_ept_pool_used = 1; /* Page 0 is the root Shadow EPT PML4 */
    n->shadow_eptp = (n->shadow_ept_pool_pa & EPT_ADDR_MASK) | (3ULL << 3) | 6ULL;
    return STATUS_SUCCESS;
#endif
}

void NwShadowEptFlush(NW_NESTED_VMX* n) {
    if (!n || !n->shadow_ept_pool_va) return;
    /* Reset root PML4 and recycle all intermediate shadow pages in O(1) at DISPATCH_LEVEL */
    RtlZeroMemory(n->shadow_ept_pool_va, PAGE_SIZE);
    n->shadow_ept_pool_used = 1;
    if (n->shadow_eptp) {
        struct { ULONG64 eptp; ULONG64 zero; } desc = { n->shadow_eptp, 0 };
        NwAsmInvept(1, &desc);
    }
}

void NwShadowEptDestroy(NW_NESTED_VMX* n) {
    if (!n) return;
    if (n->shadow_ept_pool_va) {
        MmFreeContiguousMemory(n->shadow_ept_pool_va);
        n->shadow_ept_pool_va = NULL;
    }
    n->shadow_ept_pool_pa = 0;
    n->shadow_ept_pool_pages = 0;
    n->shadow_ept_pool_used = 0;
    n->shadow_eptp = 0;
    n->cached_ept12_ptr = 0;
    n->shadow_ept_active = FALSE;
}

static ULONG64* NwShadowPoolAllocPage(NW_NESTED_VMX* n, ULONG64* out_pa) {
    if (!n->shadow_ept_pool_va || n->shadow_ept_pool_used >= n->shadow_ept_pool_pages) return NULL;
    ULONG32 idx = n->shadow_ept_pool_used++;
    ULONG64* va = (ULONG64*)((PUCHAR)n->shadow_ept_pool_va + ((SIZE_T)idx * PAGE_SIZE));
    RtlZeroMemory(va, PAGE_SIZE);
    *out_pa = n->shadow_ept_pool_pa + ((ULONG64)idx * PAGE_SIZE);
    return va;
}

static ULONG64* NwShadowPoolPaToVa(NW_NESTED_VMX* n, ULONG64 pa) {
    if (!n->shadow_ept_pool_va || pa < n->shadow_ept_pool_pa) return NULL;
    ULONG64 diff = pa - n->shadow_ept_pool_pa;
    if (diff >= (ULONG64)n->shadow_ept_pool_pages * PAGE_SIZE) return NULL;
    return (ULONG64*)((PUCHAR)n->shadow_ept_pool_va + diff);
}

static BOOLEAN NwShadowEptMapPage(NW_NESTED_VMX* n, ULONG64 l2_gpa, ULONG64 hpa, ULONG64 perms) {
    /* If pool is close to full (< 4 pages left for worst-case 3-level walk), recycle cleanly */
    if (n->shadow_ept_pool_used + 4u > n->shadow_ept_pool_pages) {
        NwShadowEptFlush(n);
    }

    ULONG64* pml4 = (ULONG64*)n->shadow_ept_pool_va;
    ULONG32 i4 = (ULONG32)((l2_gpa >> 39) & 0x1FF);
    ULONG32 i3 = (ULONG32)((l2_gpa >> 30) & 0x1FF);
    ULONG32 i2 = (ULONG32)((l2_gpa >> 21) & 0x1FF);
    ULONG32 i1 = (ULONG32)((l2_gpa >> 12) & 0x1FF);

    ULONG64* pdpt = NULL;
    if ((pml4[i4] & 0x7ULL) == 0) {
        ULONG64 pa = 0;
        pdpt = NwShadowPoolAllocPage(n, &pa);
        if (!pdpt) return FALSE;
        pml4[i4] = (pa & EPT_ADDR_MASK) | EPT_READ | EPT_WRITE | EPT_EXEC;
    } else {
        pdpt = NwShadowPoolPaToVa(n, pml4[i4] & EPT_ADDR_MASK);
        if (!pdpt) return FALSE;
    }

    ULONG64* pd = NULL;
    if ((pdpt[i3] & 0x7ULL) == 0) {
        ULONG64 pa = 0;
        pd = NwShadowPoolAllocPage(n, &pa);
        if (!pd) return FALSE;
        pdpt[i3] = (pa & EPT_ADDR_MASK) | EPT_READ | EPT_WRITE | EPT_EXEC;
    } else {
        pd = NwShadowPoolPaToVa(n, pdpt[i3] & EPT_ADDR_MASK);
        if (!pd) return FALSE;
    }

    ULONG64* pt = NULL;
    if ((pd[i2] & 0x7ULL) == 0) {
        ULONG64 pa = 0;
        pt = NwShadowPoolAllocPage(n, &pa);
        if (!pt) return FALSE;
        pd[i2] = (pa & EPT_ADDR_MASK) | EPT_READ | EPT_WRITE | EPT_EXEC;
    } else {
        pt = NwShadowPoolPaToVa(n, pd[i2] & EPT_ADDR_MASK);
        if (!pt) return FALSE;
    }

    pt[i1] = (hpa & EPT_ADDR_MASK) | (perms & 0x7ULL) | EPT_MEMTYPE_WB;
    return TRUE;
}

/*
 * Walk L1's EPT12 for l2_gpa -> l1_gpa, then L0's EPT01 for l1_gpa -> hpa,
 * and install the merged translation into Shadow EPT02.
 * Returns TRUE if resolved transparently (resume L2); FALSE if genuine EPT12
 * violation (reflect EPT violation to L1).
 */
BOOLEAN NwShadowEptHandleViolation(NW_VM* vm, NW_VCPU* vcpu, ULONG64 l2_gpa, ULONG64 exit_qual) {
    NW_NESTED_VMX* n = &vcpu->nested;
    if (!n->shadow_ept_active || !n->shadow_ept_pool_va) return FALSE;

    ULONG64 ept12_root = n->vmcs12.ept_pointer & EPT_ADDR_MASK;
    if (ept12_root == 0) return FALSE;

    ULONG64 req_access = exit_qual & 0x7ULL; /* bit0=R, bit1=W, bit2=X */
    ULONG64 eff_l1_perms = 0x7ULL;
    ULONG64 l1_gpa = 0;

    ULONG32 i4 = (ULONG32)((l2_gpa >> 39) & 0x1FF);
    ULONG32 i3 = (ULONG32)((l2_gpa >> 30) & 0x1FF);
    ULONG32 i2 = (ULONG32)((l2_gpa >> 21) & 0x1FF);
    ULONG32 i1 = (ULONG32)((l2_gpa >> 12) & 0x1FF);

    ULONG64 e4 = 0, e3 = 0, e2 = 0, e1 = 0;
    if (!NwEptReadGuestBytes(vm, ept12_root + ((ULONG64)i4 * 8), &e4, 8)) return FALSE;
    if ((e4 & 0x7ULL) == 0) return FALSE;
    eff_l1_perms &= (e4 & 0x7ULL);

    if (!NwEptReadGuestBytes(vm, (e4 & EPT_ADDR_MASK) + ((ULONG64)i3 * 8), &e3, 8)) return FALSE;
    if ((e3 & 0x7ULL) == 0) return FALSE;
    eff_l1_perms &= (e3 & 0x7ULL);
    if (e3 & (1ULL << 7)) { /* 1 GB EPT12 huge page */
        l1_gpa = (e3 & 0x000FFFFFC0000000ULL) | (l2_gpa & 0x3FFFFFFFULL);
        goto resolved_ept12;
    }

    if (!NwEptReadGuestBytes(vm, (e3 & EPT_ADDR_MASK) + ((ULONG64)i2 * 8), &e2, 8)) return FALSE;
    if ((e2 & 0x7ULL) == 0) return FALSE;
    eff_l1_perms &= (e2 & 0x7ULL);
    if (e2 & (1ULL << 7)) { /* 2 MB EPT12 large page */
        l1_gpa = (e2 & 0x000FFFFFFFE00000ULL) | (l2_gpa & 0x1FFFFFULL);
        goto resolved_ept12;
    }

    if (!NwEptReadGuestBytes(vm, (e2 & EPT_ADDR_MASK) + ((ULONG64)i1 * 8), &e1, 8)) return FALSE;
    if ((e1 & 0x7ULL) == 0) return FALSE;
    eff_l1_perms &= (e1 & 0x7ULL);
    l1_gpa = (e1 & EPT_ADDR_MASK) | (l2_gpa & 0xFFFULL);

resolved_ept12:
    /* If L2 attempted an access forbidden by L1's EPT12, reflect violation to L1 */
    if ((eff_l1_perms & req_access) != req_access) {
        return FALSE;
    }

    /* Translate L1 GPA -> Host Physical Address through L0's EPT01 */
    ULONG64 hpa = 0, l0_perms = 0;
    if (!NwEptTranslateGpaToHpa(vm, l1_gpa, &hpa, &l0_perms)) {
        return FALSE;
    }
    ULONG64 merged_perms = eff_l1_perms & l0_perms;
    if ((merged_perms & req_access) != req_access) {
        return FALSE;
    }

    if (!NwShadowEptMapPage(n, l2_gpa & ~0xFFFULL, hpa & ~0xFFFULL, merged_perms)) {
        return FALSE;
    }
    return TRUE;
}
