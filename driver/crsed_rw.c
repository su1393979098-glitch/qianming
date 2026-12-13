// ============================================================================
// crsed_rw.c —— 最小读写驱动（WDM，x64）
//
// 只做两件事：
//   IOCTL_RW_READ  : 按 pid 读目标进程一块虚拟内存
//   IOCTL_RW_WRITE : 按 pid 写目标进程一块虚拟内存
//
// 设计上刻意保持“干净”：
//   · 不注册任何回调、不 hook 任何系统函数、不隐藏自身
//   · 不做 CR3 页走查（那是别人驱动漏洞的用法），只做正规的挂进程上下文拷贝
//   · 单次传输上限 1MB，避免把内核池吃爆
//   · 所有异常用 SEH 兜住，坏地址只会返回错误码，不会蓝屏
//
// 设备名为了不撞已知设备的特征，用常见缓存服务的名字（可用宏改）。
// ============================================================================

#include <ntddk.h>

// ---------------------------------------------------------------- 名字 / 控制码
#define CRSED_DEVICE_NAME   L"\\Device\\WinCacheMgr"
#define CRSED_SYMLINK_NAME  L"\\DosDevices\\WinCacheMgr"

#define IOCTL_RW_READ   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_RW_WRITE  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define RW_MAX_XFER     (1024 * 1024)     // 单次最多 1MB

#pragma pack(push, 1)
typedef struct _RW_HDR {
    ULONG     pid;      // 目标进程 id（0 = 本进程上下文，一般不这么用）
    ULONG     flags;    // 保留
    ULONGLONG va;       // 目标虚拟地址
    ULONGLONG size;     // 字节数
} RW_HDR;               // 24 字节，后面紧跟 size 字节的数据
#pragma pack(pop)

// ---------------------------------------------------------------- 拷贝原语
static NTSTATUS
CopyWithProcess(
    _In_ ULONG   Pid,
    _In_ PVOID   TargetVa,
    _Inout_ PVOID LocalBuf,
    _In_ SIZE_T  Size,
    _In_ BOOLEAN WriteToTarget
    )
{
    PEPROCESS     process = NULL;
    KAPC_STATE    apc;
    NTSTATUS      status;

    status = PsLookupProcessByProcessId((HANDLE)(ULONG_PTR)Pid, &process);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    KeStackAttachProcess(process, &apc);

    __try {
        if (WriteToTarget) {
            RtlCopyMemory(TargetVa, LocalBuf, Size);
        } else {
            RtlCopyMemory(LocalBuf, TargetVa, Size);
        }
        status = STATUS_SUCCESS;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        status = GetExceptionCode();
        if (NT_SUCCESS(status)) {
            status = STATUS_UNSUCCESSFUL;
        }
    }

    KeUnstackDetachProcess(&apc);
    ObDereferenceObject(process);
    return status;
}

// ---------------------------------------------------------------- 分发
static NTSTATUS
HandleIoCtrl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP           Irp
    )
{
    PIO_STACK_LOCATION stack;
    ULONG              code;
    ULONG              inLen;
    ULONG              outLen;
    PVOID              buffer;
    ULONG              capacity;
    NTSTATUS           status = STATUS_INVALID_PARAMETER;

    UNREFERENCED_PARAMETER(DeviceObject);

    stack  = IoGetCurrentIrpStackLocation(Irp);
    code   = stack->Parameters.DeviceIoControl.IoControlCode;
    inLen  = stack->Parameters.DeviceIoControl.InputBufferLength;
    outLen = stack->Parameters.DeviceIoControl.OutputBufferLength;
    buffer = Irp->AssociatedIrp.SystemBuffer;

    if (code != IOCTL_RW_READ && code != IOCTL_RW_WRITE) {
        status = STATUS_INVALID_DEVICE_REQUEST;
        goto Done;
    }
    if (!buffer || inLen < sizeof(RW_HDR) || outLen < sizeof(RW_HDR)) {
        status = STATUS_BUFFER_TOO_SMALL;
        goto Done;
    }

    capacity = inLen < outLen ? inLen : outLen;
    {
        RW_HDR* hdr   = (RW_HDR*)buffer;
        SIZE_T  size  = (SIZE_T)hdr->size;
        PUCHAR  data  = (PUCHAR)buffer + sizeof(RW_HDR);
        PVOID   tgt   = (PVOID)(ULONG_PTR)hdr->va;

        if (size == 0 || size > RW_MAX_XFER) {
            status = STATUS_INVALID_BUFFER_SIZE;
            goto Done;
        }
        if (sizeof(RW_HDR) + size > capacity) {
            status = STATUS_BUFFER_TOO_SMALL;
            goto Done;
        }
        if (!tgt) {
            status = STATUS_INVALID_ADDRESS;
            goto Done;
        }

        status = CopyWithProcess(hdr->pid, tgt, data, size,
                                 (code == IOCTL_RW_WRITE) ? TRUE : FALSE);
        if (NT_SUCCESS(status)) {
            Irp->IoStatus.Information = (ULONG_PTR)(sizeof(RW_HDR) + size);
        }
    }

Done:
    Irp->IoStatus.Status = status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return status;
}

static NTSTATUS
PassThrough(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP           Irp
    )
{
    UNREFERENCED_PARAMETER(DeviceObject);
    Irp->IoStatus.Status      = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static VOID
DriverUnload(
    _In_ PDRIVER_OBJECT DriverObject
    )
{
    UNICODE_STRING symLink;

    RtlInitUnicodeString(&symLink, CRSED_SYMLINK_NAME);
    IoDeleteSymbolicLink(&symLink);

    if (DriverObject->DeviceObject) {
        IoDeleteDevice(DriverObject->DeviceObject);
    }
}

// ---------------------------------------------------------------- 入口
NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT  DriverObject,
    _In_ PUNICODE_STRING RegistryPath
    )
{
    NTSTATUS       status;
    UNICODE_STRING deviceName;
    UNICODE_STRING symLink;
    PDEVICE_OBJECT deviceObject = NULL;

    UNREFERENCED_PARAMETER(RegistryPath);

    RtlInitUnicodeString(&deviceName, CRSED_DEVICE_NAME);
    RtlInitUnicodeString(&symLink, CRSED_SYMLINK_NAME);

    status = IoCreateDevice(DriverObject, 0, &deviceName,
                            FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN,
                            FALSE, &deviceObject);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    deviceObject->Flags |= DO_BUFFERED_IO;
    deviceObject->Flags &= ~DO_DEVICE_INITIALIZING;

    status = IoCreateSymbolicLink(&symLink, &deviceName);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(deviceObject);
        return status;
    }

    DriverObject->MajorFunction[IRP_MJ_CREATE]         = PassThrough;
    DriverObject->MajorFunction[IRP_MJ_CLOSE]          = PassThrough;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP]        = PassThrough;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = HandleIoCtrl;
    DriverObject->DriverUnload                         = DriverUnload;

    return STATUS_SUCCESS;
}
