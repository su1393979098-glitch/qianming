// ============================================================================
// blank_test.c —— “空白签名测试驱动”
//
// 这个文件里**没有任何读写内存的代码**，只做：
//   1) 建一个设备 \Device\BlankSigTest，方便确认它真的加载了
//   2) 卸载时清理干净
//
// 用途：拿对方的证书签这个文件，先验证
//   · Windows 认不认这张证书（能不能加载）
//   · BE 在比赛期间看到“新驱动加载”会有什么反应
//   · 杀软会不会直接杀
// 验完再决定要不要把真正的 crsed_rw.sys 交给对方签。
//
// 对方签完把文件发回来，先对 SHA256 —— 和你发出去的那份不一样就别用。
// ============================================================================

#include <ntddk.h>

#define BLANK_DEVICE_NAME  L"\\Device\\BlankSigTest"
#define BLANK_SYMLINK_NAME L"\\DosDevices\\BlankSigTest"

static NTSTATUS
DispatchNothing(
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
BlankUnload(
    _In_ PDRIVER_OBJECT DriverObject
    )
{
    UNICODE_STRING symLink;

    RtlInitUnicodeString(&symLink, BLANK_SYMLINK_NAME);
    IoDeleteSymbolicLink(&symLink);

    if (DriverObject->DeviceObject) {
        IoDeleteDevice(DriverObject->DeviceObject);
    }
}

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

    RtlInitUnicodeString(&deviceName, BLANK_DEVICE_NAME);
    RtlInitUnicodeString(&symLink, BLANK_SYMLINK_NAME);

    status = IoCreateDevice(DriverObject, 0, &deviceName,
                            FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN,
                            FALSE, &deviceObject);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    deviceObject->Flags &= ~DO_DEVICE_INITIALIZING;

    status = IoCreateSymbolicLink(&symLink, &deviceName);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(deviceObject);
        return status;
    }

    DriverObject->MajorFunction[IRP_MJ_CREATE]         = DispatchNothing;
    DriverObject->MajorFunction[IRP_MJ_CLOSE]          = DispatchNothing;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP]        = DispatchNothing;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = DispatchNothing;
    DriverObject->DriverUnload                         = BlankUnload;

    return STATUS_SUCCESS;
}
