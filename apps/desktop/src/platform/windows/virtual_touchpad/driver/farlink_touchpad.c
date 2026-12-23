// Optional UMDF precision touchpad for hosts without synthetic touchpads.
#include <windows.h>

#include <wdf.h>

#include <hidport.h>

#include "descriptor.h"

static const HID_DESCRIPTOR kHid = {
    sizeof(HID_DESCRIPTOR),
    HID_HID_DESCRIPTOR_TYPE,
    0x0111,
    0,
    1,
    {{HID_REPORT_DESCRIPTOR_TYPE, sizeof(kDescriptor)}}};
#define QUEUE_SIZE 32

typedef struct {
  WDFQUEUE reads;
  WDFTIMER timer;
  UCHAR mode, switches;
  UCHAR frames[QUEUE_SIZE][PAD_BYTES];
  UCHAR last[PAD_BYTES];
  unsigned first, count;
  ULONGLONG last_activity;
} PAD;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(PAD, GetPad)
DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD AddPad;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL Handle;
static EVT_WDF_TIMER Expire;

static NTSTATUS Reply(WDFREQUEST request, const void* bytes, size_t size) {
  WDFMEMORY out;
  NTSTATUS status = WdfRequestRetrieveOutputMemory(request, &out);
  if (NT_SUCCESS(status))
    status = WdfMemoryCopyFromBuffer(out, 0, (PVOID)bytes, size);
  if (NT_SUCCESS(status)) WdfRequestSetInformation(request, size);
  return status;
}

// Queue and timer callbacks share the device's synchronization scope.
static void Deliver(PAD* pad) {
  WDFREQUEST read;
  while (pad->count &&
         NT_SUCCESS(WdfIoQueueRetrieveNextRequest(pad->reads, &read))) {
    NTSTATUS status = Reply(read, pad->frames[pad->first], PAD_BYTES);
    if (NT_SUCCESS(status)) {
      pad->first = (pad->first + 1) % QUEUE_SIZE;
      --pad->count;
    }
    WdfRequestComplete(read, status);
  }
}
static void Push(PAD* pad, const UCHAR* bytes) {
  UCHAR* frame = pad->frames[(pad->first + pad->count) % QUEUE_SIZE];
  RtlCopyMemory(frame, bytes, PAD_BYTES);
  frame[0] = PAD_INPUT;
  ++pad->count;
  Deliver(pad);
}
static void Lift(PAD* pad) {
  UCHAR up[PAD_BYTES] = {0};
  unsigned i;
  for (i = 0; i < pad->last[PAD_COUNT]; ++i) {
    const UCHAR* from = pad->last + 1 + i * 5;
    UCHAR* to = up + 1 + up[PAD_COUNT] * 5;
    if (!(from[0] & 2)) continue;
    RtlCopyMemory(to, from, 5);
    to[0] &= 0xfd;
    ++up[PAD_COUNT];
  }
  if (up[PAD_COUNT]) {
    USHORT scan =
        (USHORT)(pad->last[PAD_SCAN] + (pad->last[PAD_SCAN + 1] << 8) + 1);
    up[PAD_SCAN] = (UCHAR)scan;
    up[PAD_SCAN + 1] = (UCHAR)(scan >> 8);
    Push(pad, up);
  }
  RtlZeroMemory(pad->last, PAD_BYTES);
}
static void Expire(WDFTIMER timer) {
  PAD* pad = GetPad((WDFDEVICE)WdfTimerGetParentObject(timer));
  ULONGLONG age = GetTickCount64() - pad->last_activity;
  if (age >= 1500)
    Lift(pad);
  else
    WdfTimerStart(timer, WDF_REL_TIMEOUT_IN_MS(1500 - age));
}
static BOOLEAN Enabled(const PAD* pad) {
  return (BOOLEAN)(pad->mode == 3 && (pad->switches & 1));
}
static NTSTATUS Feature(PAD* pad, WDFREQUEST request, const UCHAR* bytes) {
  // mshidumdf supplies the report ID in the input buffer for GET_FEATURE.
  UCHAR out[257] = {0};
  out[0] = bytes[0];
  switch (out[0]) {
    case PAD_MODE:
      out[1] = pad->mode;
      break;
    case PAD_SWITCH:
      out[1] = pad->switches;
      break;
    case PAD_CAPS:
      out[1] = 0x20 | PAD_FINGERS;
      break;  // discrete buttons
    case PAD_STATUS:
      out[1] = Enabled(pad);
      break;
    // Windows 10 requires this feature. No claim of PTP certification.
    case PAD_CERT:
      return Reply(request, out, sizeof(out));
    default:
      return STATUS_INVALID_PARAMETER;
  }
  return Reply(request, out, 2);
}
static NTSTATUS Receive(PAD* pad, WDFREQUEST request, ULONG code) {
  void* input;
  size_t len;
  const UCHAR* data;
  NTSTATUS status = WdfRequestRetrieveInputBuffer(request, 1, &input, &len);
  if (!NT_SUCCESS(status)) return status;
  data = (const UCHAR*)input;
  if (code == IOCTL_UMDF_HID_GET_FEATURE) return Feature(pad, request, data);
  if (code == IOCTL_UMDF_HID_SET_FEATURE) {
    if (len < 2) return STATUS_INVALID_PARAMETER;
    if (data[0] == PAD_MODE)
      pad->mode = data[1] == 3 ? 3 : 0;
    else if (data[0] == PAD_SWITCH)
      pad->switches = data[1] & 3;
    else
      return STATUS_INVALID_PARAMETER;
    if (!Enabled(pad)) Lift(pad);
    WdfRequestSetInformation(request, 2);
    return STATUS_SUCCESS;
  }
  if (!Enabled(pad)) return STATUS_DEVICE_NOT_READY;
  if (len != PAD_BYTES || !ValidPadReport(data))
    return STATUS_INVALID_PARAMETER;
  // Always reserve room for the final lift if the service disappears.
  if (pad->count >= QUEUE_SIZE - 1) return STATUS_DEVICE_BUSY;
  RtlCopyMemory(pad->last, data, PAD_BYTES);
  pad->last_activity = GetTickCount64();
  WdfTimerStart(pad->timer, WDF_REL_TIMEOUT_IN_MS(1500));
  Push(pad, data);
  WdfRequestSetInformation(request, PAD_BYTES);
  return STATUS_SUCCESS;
}
static void Handle(WDFQUEUE queue, WDFREQUEST request, size_t output,
                   size_t input, ULONG code) {
  PAD* pad = GetPad(WdfIoQueueGetDevice(queue));
  NTSTATUS status;
  UNREFERENCED_PARAMETER(input);
  UNREFERENCED_PARAMETER(output);
  switch (code) {
    case IOCTL_HID_GET_DEVICE_DESCRIPTOR:
      status = Reply(request, &kHid, sizeof(kHid));
      break;
    case IOCTL_HID_GET_REPORT_DESCRIPTOR:
      status = Reply(request, kDescriptor, sizeof(kDescriptor));
      break;
    case IOCTL_HID_GET_DEVICE_ATTRIBUTES: {
      HID_DEVICE_ATTRIBUTES attr;
      RtlZeroMemory(&attr, sizeof(attr));
      attr.Size = sizeof(attr);
      attr.VendorID = PAD_VENDOR;
      attr.ProductID = PAD_PRODUCT;
      attr.VersionNumber = 0x100;
      status = Reply(request, &attr, sizeof(attr));
      break;
    }
    case IOCTL_HID_READ_REPORT:
      status = WdfRequestForwardToIoQueue(request, pad->reads);
      if (NT_SUCCESS(status)) {
        Deliver(pad);
        return;
      }
      break;
    case IOCTL_UMDF_HID_GET_FEATURE:
    case IOCTL_UMDF_HID_SET_FEATURE:
    case IOCTL_HID_WRITE_REPORT:
    case IOCTL_UMDF_HID_SET_OUTPUT_REPORT:
      status = Receive(pad, request, code);
      break;
    default:
      status = STATUS_NOT_IMPLEMENTED;
  }
  WdfRequestComplete(request, status);
}
static NTSTATUS AddPad(WDFDRIVER driver, PWDFDEVICE_INIT init) {
  WDF_OBJECT_ATTRIBUTES attrs;
  WDF_IO_QUEUE_CONFIG config;
  WDF_TIMER_CONFIG timer;
  WDFDEVICE device;
  NTSTATUS status;
  PAD* pad;
  UNREFERENCED_PARAMETER(driver);
  WdfFdoInitSetFilter(init);
  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, PAD);
  attrs.SynchronizationScope = WdfSynchronizationScopeDevice;
  attrs.ExecutionLevel = WdfExecutionLevelPassive;
  status = WdfDeviceCreate(&init, &attrs, &device);
  if (!NT_SUCCESS(status)) return status;
  pad = GetPad(device);
  pad->switches = 3;
  WDF_TIMER_CONFIG_INIT(&timer, Expire);
  WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
  attrs.ParentObject = device;
  status = WdfTimerCreate(&timer, &attrs, &pad->timer);
  if (!NT_SUCCESS(status)) return status;
  WDF_IO_QUEUE_CONFIG_INIT(&config, WdfIoQueueDispatchManual);
  config.PowerManaged = WdfFalse;
  status =
      WdfIoQueueCreate(device, &config, WDF_NO_OBJECT_ATTRIBUTES, &pad->reads);
  if (!NT_SUCCESS(status)) return status;
  WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&config, WdfIoQueueDispatchParallel);
  config.EvtIoDeviceControl = Handle;
  return WdfIoQueueCreate(device, &config, WDF_NO_OBJECT_ATTRIBUTES,
                          WDF_NO_HANDLE);
}
NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry) {
  WDF_DRIVER_CONFIG config;
  WDF_DRIVER_CONFIG_INIT(&config, AddPad);
  return WdfDriverCreate(driver, registry, WDF_NO_OBJECT_ATTRIBUTES, &config,
                         WDF_NO_HANDLE);
}
