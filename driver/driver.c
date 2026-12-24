#include "noware_hv.h"

NW_GLOBAL g_nw;

static NW_VM* NwAcquireVm(ULONG32 vm_id, PFILE_OBJECT owner) {
    if (vm_id == 0 || vm_id > NW_MAX_VMS) return NULL;
    ExAcquireFastMutex(&g_nw.vm_table_lock);
    NW_VM* vm = &g_nw.vms[vm_id - 1];
    if (!vm->active || vm->destroying || (owner && vm->owner_file != owner)) {
        ExReleaseFastMutex(&g_nw.vm_table_lock);
        return NULL;
    }
    InterlockedIncrement(&vm->ref_count);
    ExReleaseFastMutex(&g_nw.vm_table_lock);
    return vm;
}

static void NwReleaseVm(NW_VM* vm) {
    if (vm) {
        InterlockedDecrement(&vm->ref_count);
    }
}

/* Must be called at PASSIVE_LEVEL WITHOUT g_nw.vm_table_lock held, after vm->destroying = TRUE */
static void NwFinalizeDestroyVm(NW_VM* vm) {
    if (!vm) return;
    /* Wait for all in-flight IOCTLs referencing this VM to drain before freeing VMCS/EPT/MDLs */
    LARGE_INTEGER delay;
    delay.QuadPart = -10000LL; /* 1 ms relative */
    while (InterlockedCompareExchange(&vm->ref_count, 0, 0) > 0) {
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }

    for (ULONG32 i = 0; i < NW_MAX_VCPUS; ++i) {
        if (vm->vcpus[i].active) {
            if (g_nw.is_amd_svm) NwSvmVcpuDestroy(&vm->vcpus[i]);
            else NwVcpuDestroy(&vm->vcpus[i]);
        }
    }
    NwEptDestroyVm(vm);

    ExAcquireFastMutex(&g_nw.vm_table_lock);
    vm->active = FALSE;
    vm->destroying = FALSE;
    vm->owner_file = NULL;
    ExReleaseFastMutex(&g_nw.vm_table_lock);
}

static void NwCleanupFileVms(PFILE_OBJECT fo) {
    for (ULONG32 i = 0; i < NW_MAX_VMS; ++i) {
        NW_VM* victim = NULL;
        ExAcquireFastMutex(&g_nw.vm_table_lock);
        if (g_nw.vms[i].active && !g_nw.vms[i].destroying &&
            (fo == NULL || g_nw.vms[i].owner_file == fo)) {
            g_nw.vms[i].destroying = TRUE;
            victim = &g_nw.vms[i];
        }
        ExReleaseFastMutex(&g_nw.vm_table_lock);
        if (victim) {
            NwFinalizeDestroyVm(victim);
        }
    }
}

static NTSTATUS NW_DRIVER_API NwDispatchCreate(PDEVICE_OBJECT dev, PIRP irp) {
    UNREFERENCED_PARAMETER(dev);
    irp->IoStatus.Status = STATUS_SUCCESS;
    irp->IoStatus.Information = 0;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS NW_DRIVER_API NwDispatchCleanup(PDEVICE_OBJECT dev, PIRP irp) {
    UNREFERENCED_PARAMETER(dev);
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    /* Immediately reclaim VMs and pinned RAM MDLs as soon as the last user handle closes */
    NwCleanupFileVms(sp->FileObject);

    irp->IoStatus.Status = STATUS_SUCCESS;
    irp->IoStatus.Information = 0;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS NW_DRIVER_API NwDispatchClose(PDEVICE_OBJECT dev, PIRP irp) {
    UNREFERENCED_PARAMETER(dev);
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    /* Idempotent safety net in case Close arrives without prior Cleanup */
    NwCleanupFileVms(sp->FileObject);

    irp->IoStatus.Status = STATUS_SUCCESS;
    irp->IoStatus.Information = 0;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS NW_DRIVER_API NwDispatchIoctl(PDEVICE_OBJECT dev, PIRP irp) {
    UNREFERENCED_PARAMETER(dev);
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
    ULONG code = sp->Parameters.DeviceIoControl.IoControlCode;
    ULONG in_len = sp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG out_len = sp->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID buf = irp->AssociatedIrp.SystemBuffer;
    PFILE_OBJECT fo = sp->FileObject;

    NTSTATUS status = STATUS_SUCCESS;
    ULONG_PTR info = 0;

    switch (code) {
        case IOCTL_NW_GET_API_VERSION: {
            if (out_len < sizeof(nw_u32)) { status = STATUS_BUFFER_TOO_SMALL; break; }
            *(nw_u32*)buf = NOWARE_HV_API_VERSION;
            info = sizeof(nw_u32);
            break;
        }

        case IOCTL_NW_CHECK_CAPS: {
            if (out_len < sizeof(struct nw_caps_info)) { status = STATUS_BUFFER_TOO_SMALL; break; }
            struct nw_caps_info* c = (struct nw_caps_info*)buf;
            RtlZeroMemory(c, sizeof(*c));
            c->api_version = NOWARE_HV_API_VERSION;
            c->max_vcpus = NW_MAX_VCPUS;
            c->capabilities = g_nw.capabilities;
            c->max_memory_slots = NW_MAX_MEM_SLOTS;
            info = sizeof(*c);
            break;
        }

        case IOCTL_NW_CREATE_VM: {
            if (!g_nw.vmx_supported && !g_nw.svm_supported) { status = STATUS_NOT_SUPPORTED; break; }
            if (out_len < sizeof(struct nw_create_vm_out)) { status = STATUS_BUFFER_TOO_SMALL; break; }
            ExAcquireFastMutex(&g_nw.vm_table_lock);
            NW_VM* found = NULL;
            for (ULONG32 i = 0; i < NW_MAX_VMS; ++i) {
                if (!g_nw.vms[i].active && !g_nw.vms[i].destroying) {
                    found = &g_nw.vms[i];
                    RtlZeroMemory(found, sizeof(*found));
                    found->vm_id = i + 1;
                    found->owner_file = fo;
                    ExInitializeFastMutex(&found->lock);
                    KeInitializeSpinLock(&found->slots_spinlock);
                    status = NwEptInitVm(found);
                    if (NT_SUCCESS(status)) {
                        found->active = TRUE;
                    } else {
                        found->owner_file = NULL;
                    }
                    break;
                }
            }
            ExReleaseFastMutex(&g_nw.vm_table_lock);
            if (!found) {
                status = STATUS_INSUFFICIENT_RESOURCES;
            } else if (NT_SUCCESS(status)) {
                struct nw_create_vm_out* out = (struct nw_create_vm_out*)buf;
                out->vm_id = found->vm_id;
                out->reserved = 0;
                info = sizeof(*out);
            }
            break;
        }

        case IOCTL_NW_DESTROY_VM: {
            if (in_len < sizeof(nw_u32)) { status = STATUS_INVALID_PARAMETER; break; }
            nw_u32 vm_id = *(nw_u32*)buf;
            NW_VM* victim = NULL;
            ExAcquireFastMutex(&g_nw.vm_table_lock);
            if (vm_id > 0 && vm_id <= NW_MAX_VMS) {
                NW_VM* cand = &g_nw.vms[vm_id - 1];
                if (cand->active && !cand->destroying && cand->owner_file == fo) {
                    cand->destroying = TRUE;
                    victim = cand;
                }
            }
            ExReleaseFastMutex(&g_nw.vm_table_lock);
            if (!victim) status = STATUS_NOT_FOUND;
            else NwFinalizeDestroyVm(victim);
            break;
        }

        case IOCTL_NW_SET_MEMORY_REGION: {
            if (in_len < sizeof(struct nw_memory_region)) { status = STATUS_INVALID_PARAMETER; break; }
            const struct nw_memory_region* req = (const struct nw_memory_region*)buf;
            NW_VM* vm = NwAcquireVm(req->vm_id, fo);
            if (!vm) { status = STATUS_NOT_FOUND; break; }
            status = NwEptSetMemoryRegion(vm, req);
            NwReleaseVm(vm);
            break;
        }

        case IOCTL_NW_CREATE_VCPU: {
            if (in_len < sizeof(struct nw_create_vcpu_in)) { status = STATUS_INVALID_PARAMETER; break; }
            const struct nw_create_vcpu_in* req = (const struct nw_create_vcpu_in*)buf;
            NW_VM* vm = NwAcquireVm(req->vm_id, fo);
            if (!vm) { status = STATUS_NOT_FOUND; break; }
            status = g_nw.is_amd_svm ? NwSvmVcpuInit(vm, req->vcpu_id) : NwVcpuInit(vm, req->vcpu_id);
            NwReleaseVm(vm);
            break;
        }

        case IOCTL_NW_GET_REGS: {
            if (in_len < sizeof(struct nw_regs) || out_len < sizeof(struct nw_regs)) {
                status = STATUS_BUFFER_TOO_SMALL; break;
            }
            struct nw_regs* r = (struct nw_regs*)buf;
            NW_VM* vm = NwAcquireVm(r->vm_id, fo);
            if (!vm || r->vcpu_id >= NW_MAX_VCPUS || !vm->vcpus[r->vcpu_id].active) {
                NwReleaseVm(vm);
                status = STATUS_NOT_FOUND; break;
            }
            status = NwVcpuGetRegs(&vm->vcpus[r->vcpu_id], r);
            NwReleaseVm(vm);
            if (NT_SUCCESS(status)) info = sizeof(*r);
            break;
        }

        case IOCTL_NW_SET_REGS: {
            if (in_len < sizeof(struct nw_regs)) { status = STATUS_INVALID_PARAMETER; break; }
            const struct nw_regs* r = (const struct nw_regs*)buf;
            NW_VM* vm = NwAcquireVm(r->vm_id, fo);
            if (!vm || r->vcpu_id >= NW_MAX_VCPUS || !vm->vcpus[r->vcpu_id].active) {
                NwReleaseVm(vm);
                status = STATUS_NOT_FOUND; break;
            }
            status = NwVcpuSetRegs(&vm->vcpus[r->vcpu_id], r);
            NwReleaseVm(vm);
            break;
        }

        case IOCTL_NW_GET_SREGS: {
            if (in_len < sizeof(struct nw_sregs) || out_len < sizeof(struct nw_sregs)) {
                status = STATUS_BUFFER_TOO_SMALL; break;
            }
            struct nw_sregs* sr = (struct nw_sregs*)buf;
            NW_VM* vm = NwAcquireVm(sr->vm_id, fo);
            if (!vm || sr->vcpu_id >= NW_MAX_VCPUS || !vm->vcpus[sr->vcpu_id].active) {
                NwReleaseVm(vm);
                status = STATUS_NOT_FOUND; break;
            }
            status = NwVcpuGetSregs(&vm->vcpus[sr->vcpu_id], sr);
            NwReleaseVm(vm);
            if (NT_SUCCESS(status)) info = sizeof(*sr);
            break;
        }

        case IOCTL_NW_SET_SREGS: {
            if (in_len < sizeof(struct nw_sregs)) { status = STATUS_INVALID_PARAMETER; break; }
            const struct nw_sregs* sr = (const struct nw_sregs*)buf;
            NW_VM* vm = NwAcquireVm(sr->vm_id, fo);
            if (!vm || sr->vcpu_id >= NW_MAX_VCPUS || !vm->vcpus[sr->vcpu_id].active) {
                NwReleaseVm(vm);
                status = STATUS_NOT_FOUND; break;
            }
            status = NwVcpuSetSregs(&vm->vcpus[sr->vcpu_id], sr);
            NwReleaseVm(vm);
            break;
        }

        case IOCTL_NW_INJECT_IRQ: {
            if (in_len < sizeof(struct nw_irq_inject)) { status = STATUS_INVALID_PARAMETER; break; }
            const struct nw_irq_inject* irq = (const struct nw_irq_inject*)buf;
            NW_VM* vm = NwAcquireVm(irq->vm_id, fo);
            if (!vm || irq->vcpu_id >= NW_MAX_VCPUS || !vm->vcpus[irq->vcpu_id].active) {
                NwReleaseVm(vm);
                status = STATUS_NOT_FOUND; break;
            }
            NW_VCPU* v = &vm->vcpus[irq->vcpu_id];
            ExAcquireFastMutex(&v->lock);
            v->pending_irq = *irq;
            v->has_pending_irq = TRUE;
            ExReleaseFastMutex(&v->lock);
            NwReleaseVm(vm);
            break;
        }

        case IOCTL_NW_RUN_VCPU: {
            if (in_len < sizeof(struct nw_run_vcpu) || out_len < sizeof(struct nw_run_vcpu)) {
                status = STATUS_BUFFER_TOO_SMALL; break;
            }
            struct nw_run_vcpu* run = (struct nw_run_vcpu*)buf;
            NW_VM* vm = NwAcquireVm(run->vm_id, fo);
            if (!vm || run->vcpu_id >= NW_MAX_VCPUS || !vm->vcpus[run->vcpu_id].active) {
                NwReleaseVm(vm);
                status = STATUS_NOT_FOUND; break;
            }
            status = g_nw.is_amd_svm ? NwSvmVcpuRun(vm, &vm->vcpus[run->vcpu_id], run)
                                     : NwVcpuRun(vm, &vm->vcpus[run->vcpu_id], run);
            NwReleaseVm(vm);
            if (NT_SUCCESS(status)) info = sizeof(*run);
            break;
        }

        case IOCTL_NW_SET_VM_CONFIG: {
            if (in_len < sizeof(struct nw_vm_config)) { status = STATUS_INVALID_PARAMETER; break; }
            const struct nw_vm_config* cfg = (const struct nw_vm_config*)buf;
            NW_VM* vm = NwAcquireVm(cfg->vm_id, fo);
            if (!vm) { status = STATUS_NOT_FOUND; break; }
            ExAcquireFastMutex(&vm->lock);
            BOOLEAN want_nested = (cfg->flags & (NW_VM_FLAG_NESTED_VTX | NW_VM_FLAG_NESTED_SVM)) != 0;
            BOOLEAN have_nested = (g_nw.capabilities & (NW_CAP_NESTED_VTX | NW_CAP_NESTED_SVM)) != 0;
            if (want_nested && !have_nested) {
                status = STATUS_NOT_SUPPORTED;
            } else {
                vm->nested_vtx_enabled = want_nested;
                status = STATUS_SUCCESS;
            }
            ExReleaseFastMutex(&vm->lock);
            NwReleaseVm(vm);
            break;
        }

        default:
            status = STATUS_INVALID_DEVICE_REQUEST;
            break;
    }

    irp->IoStatus.Status = status;
    irp->IoStatus.Information = info;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}

static void NW_DRIVER_API NwDriverUnload(PDRIVER_OBJECT drv) {
    NwCleanupFileVms(NULL);

    if (g_nw.is_amd_svm) NwSvmGlobalShutdown();
    else NwVmxGlobalShutdown();

    UNICODE_STRING sym;
    RtlInitUnicodeString(&sym, NOWARE_HV_SYMLINK);
    IoDeleteSymbolicLink(&sym);
    if (drv->DeviceObject) IoDeleteDevice(drv->DeviceObject);
}

NTSTATUS NW_DRIVER_API DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg_path) {
    UNREFERENCED_PARAMETER(reg_path);
    RtlZeroMemory(&g_nw, sizeof(g_nw));
    ExInitializeFastMutex(&g_nw.vm_table_lock);

    NTSTATUS status = NwVmxGlobalInit();
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (!g_nw.vmx_supported) {
        status = NwSvmGlobalInit();
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    UNICODE_STRING dev_name, sym_name;
    RtlInitUnicodeString(&dev_name, NOWARE_HV_DEVICE_NAME);
    RtlInitUnicodeString(&sym_name, NOWARE_HV_SYMLINK);

    PDEVICE_OBJECT dev_obj = NULL;
    status = IoCreateDevice(drv, 0, &dev_name, FILE_DEVICE_NOWARE_HV, FILE_DEVICE_SECURE_OPEN, FALSE, &dev_obj);
    if (!NT_SUCCESS(status)) {
        if (g_nw.is_amd_svm) NwSvmGlobalShutdown();
        else NwVmxGlobalShutdown();
        return status;
    }

    status = IoCreateSymbolicLink(&sym_name, &dev_name);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(dev_obj);
        if (g_nw.is_amd_svm) NwSvmGlobalShutdown();
        else NwVmxGlobalShutdown();
        return status;
    }

    drv->MajorFunction[IRP_MJ_CREATE]  = NwDispatchCreate;
    drv->MajorFunction[IRP_MJ_CLEANUP] = NwDispatchCleanup;
    drv->MajorFunction[IRP_MJ_CLOSE]   = NwDispatchClose;
    drv->MajorFunction[IRP_MJ_DEVICE_CONTROL] = NwDispatchIoctl;
    drv->DriverUnload = NwDriverUnload;
    dev_obj->Flags |= DO_BUFFERED_IO;
    dev_obj->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}
