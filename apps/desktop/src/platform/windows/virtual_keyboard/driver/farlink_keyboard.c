// A keyboard that exists only in software. Its key strokes reach Windows
// through the HID stack, like those of a keyboard on the desk, so programs
// that refuse injected input, such as protected password fields, accept them.
// It types what the Farlink service signed and nothing else.

#include <windows.h>
#include <bcrypt.h>
#include <wdf.h>
#include <hidport.h>

#include "../virtual_keyboard_protocol.h"

#define QUEUED_REPORTS 64
#define HASH_SIZE 32

static const UCHAR kReportDescriptor[] = {
    0x05, 0x01,        // Usage Page (Generic Desktop)
    0x09, 0x06,        // Usage (Keyboard)
    0xA1, 0x01,        // Collection (Application)
    0x85, FARLINK_KEYBOARD_INPUT_REPORT,
    0x05, 0x07,        //   Usage Page (Keyboard)
    0x19, 0xE0,        //   Usage Minimum (Left Control)
    0x29, 0xE7,        //   Usage Maximum (Right GUI)
    0x15, 0x00,        //   Logical Minimum (0)
    0x25, 0x01,        //   Logical Maximum (1)
    0x75, 0x01,        //   Report Size (1)
    0x95, 0x08,        //   Report Count (8)
    0x81, 0x02,        //   Input (Data, Variable, Absolute)
    0x75, 0x08,        //   Report Size (8)
    0x95, 0x01,        //   Report Count (1)
    0x81, 0x01,        //   Input (Constant)
    0x19, 0x00,        //   Usage Minimum (0)
    0x29, 0xFF,        //   Usage Maximum (255)
    0x15, 0x00,        //   Logical Minimum (0)
    0x26, 0xFF, 0x00,  //   Logical Maximum (255)
    0x75, 0x08,        //   Report Size (8)
    0x95, 0x06,        //   Report Count (6)
    0x81, 0x00,        //   Input (Data, Array)
    0xC0,              // End Collection
    0x06, 0x00, 0xFF,  // Usage Page (Vendor Defined)
    0x09, 0x01,        // Usage (1)
    0xA1, 0x01,        // Collection (Application)
    0x85, FARLINK_KEYBOARD_CONTROL_REPORT,
    0x09, 0x01,        //   Usage (1)
    0x15, 0x00,        //   Logical Minimum (0)
    0x26, 0xFF, 0x00,  //   Logical Maximum (255)
    0x75, 0x08,        //   Report Size (8)
    0x95, FARLINK_KEYBOARD_CONTROL_SIZE - 1,
    0x91, 0x02,        //   Output (Data, Variable, Absolute)
    0xC0,              // End Collection
};

static const HID_DESCRIPTOR kHidDescriptor = {
    sizeof(HID_DESCRIPTOR),
    HID_HID_DESCRIPTOR_TYPE,
    0x0111,
    0,
    1,
    {{HID_REPORT_DESCRIPTOR_TYPE, sizeof(kReportDescriptor)}},
};

typedef struct _KEYBOARD {
  // Windows leaves its read requests here until a report is ready.
  WDFQUEUE reads;
  WDFSPINLOCK lock;
  UCHAR reports[QUEUED_REPORTS][FARLINK_KEYBOARD_INPUT_SIZE];
  ULONG first;
  ULONG count;
  BCRYPT_ALG_HANDLE ecdsa;
  BCRYPT_ALG_HANDLE sha256;
  // The service's public key, as it was last read from the registry.
  BCRYPT_KEY_HANDLE key;
  UCHAR key_blob[FARLINK_KEYBOARD_PUBLIC_KEY_SIZE];
  // The highest counter this key has signed so far.
  ULONG counter;
} KEYBOARD;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(KEYBOARD, GetKeyboard)

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD AddKeyboard;
static EVT_WDF_OBJECT_CONTEXT_CLEANUP ForgetKeyboard;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL HandleRequest;

static NTSTATUS Reply(WDFREQUEST request, const VOID* bytes, size_t size) {
  WDFMEMORY memory;
  NTSTATUS status = WdfRequestRetrieveOutputMemory(request, &memory);
  if (!NT_SUCCESS(status)) return status;
  status = WdfMemoryCopyFromBuffer(memory, 0, (PVOID)bytes, size);
  if (NT_SUCCESS(status)) WdfRequestSetInformation(request, size);
  return status;
}

// The service publishes a new key every time it starts. True when the
// registry holds a key other than the one in use, which then replaces it.
static BOOLEAN LoadKey(KEYBOARD* keyboard) {
  UCHAR blob[FARLINK_KEYBOARD_PUBLIC_KEY_SIZE];
  DWORD size = sizeof(blob);
  BCRYPT_KEY_HANDLE key;
  if (RegGetValueW(HKEY_LOCAL_MACHINE, FARLINK_KEYBOARD_REGISTRY_KEY,
                   FARLINK_KEYBOARD_PUBLIC_KEY_VALUE, RRF_RT_REG_BINARY, NULL,
                   blob, &size) != ERROR_SUCCESS ||
      size != sizeof(blob) ||
      (keyboard->key && RtlEqualMemory(blob, keyboard->key_blob, sizeof(blob))) ||
      !NT_SUCCESS(BCryptImportKeyPair(keyboard->ecdsa, NULL, BCRYPT_ECCPUBLIC_BLOB,
                                      &key, blob, sizeof(blob), 0)))
    return FALSE;
  if (keyboard->key) BCryptDestroyKey(keyboard->key);
  keyboard->key = key;
  RtlCopyMemory(keyboard->key_blob, blob, sizeof(blob));
  keyboard->counter = 0;
  return TRUE;
}

static BOOLEAN Signed(const KEYBOARD* keyboard, UCHAR* hash, const UCHAR* signature) {
  return keyboard->key &&
         NT_SUCCESS(BCryptVerifySignature(keyboard->key, NULL, hash, HASH_SIZE,
                                          (PUCHAR)signature,
                                          FARLINK_KEYBOARD_SIGNATURE_SIZE, 0));
}

static NTSTATUS QueueKeyState(KEYBOARD* keyboard, WDFREQUEST request) {
  WDFMEMORY memory;
  const UCHAR* report;
  const UCHAR* signature;
  UCHAR hash[HASH_SIZE];
  ULONG counter;
  size_t size;
  NTSTATUS status = WdfRequestRetrieveInputMemory(request, &memory);
  if (!NT_SUCCESS(status)) return status;
  report = (const UCHAR*)WdfMemoryGetBuffer(memory, &size);
  if (size < FARLINK_KEYBOARD_CONTROL_SIZE ||
      report[0] != FARLINK_KEYBOARD_CONTROL_REPORT)
    return STATUS_INVALID_PARAMETER;
  signature = report + 1 + FARLINK_KEYBOARD_SIGNED_SIZE;
  RtlCopyMemory(&counter, report + 1 + FARLINK_KEYBOARD_STATE_SIZE, sizeof(counter));
  status = BCryptHash(keyboard->sha256, NULL, 0, (PUCHAR)report + 1,
                      FARLINK_KEYBOARD_SIGNED_SIZE, hash, sizeof(hash));
  if (!NT_SUCCESS(status)) return status;

  WdfSpinLockAcquire(keyboard->lock);
  if (!Signed(keyboard, hash, signature) &&
      !(LoadKey(keyboard) && Signed(keyboard, hash, signature))) {
    status = STATUS_ACCESS_DENIED;
  } else if (counter <= keyboard->counter) {
    // Each signature is good for one report.
    status = STATUS_ACCESS_DENIED;
  } else if (keyboard->count == QUEUED_REPORTS) {
    status = STATUS_DEVICE_BUSY;
  } else {
    UCHAR* slot =
        keyboard->reports[(keyboard->first + keyboard->count) % QUEUED_REPORTS];
    slot[0] = FARLINK_KEYBOARD_INPUT_REPORT;
    RtlCopyMemory(slot + 1, report + 1, FARLINK_KEYBOARD_STATE_SIZE);
    keyboard->count++;
    keyboard->counter = counter;
  }
  WdfSpinLockRelease(keyboard->lock);
  if (NT_SUCCESS(status))
    WdfRequestSetInformation(request, FARLINK_KEYBOARD_CONTROL_SIZE);
  return status;
}

// Reports leave in the order they arrived, one for each waiting read.
static VOID DeliverReports(KEYBOARD* keyboard) {
  WDFREQUEST read;
  WdfSpinLockAcquire(keyboard->lock);
  while (keyboard->count != 0 &&
         NT_SUCCESS(WdfIoQueueRetrieveNextRequest(keyboard->reads, &read))) {
    const NTSTATUS status = Reply(read, keyboard->reports[keyboard->first],
                                  FARLINK_KEYBOARD_INPUT_SIZE);
    keyboard->first = (keyboard->first + 1) % QUEUED_REPORTS;
    keyboard->count--;
    WdfRequestComplete(read, status);
  }
  WdfSpinLockRelease(keyboard->lock);
}

static VOID HandleRequest(WDFQUEUE queue, WDFREQUEST request, size_t output_size,
                          size_t input_size, ULONG code) {
  KEYBOARD* keyboard = GetKeyboard(WdfIoQueueGetDevice(queue));
  NTSTATUS status;
  UNREFERENCED_PARAMETER(output_size);
  UNREFERENCED_PARAMETER(input_size);

  switch (code) {
    case IOCTL_HID_GET_DEVICE_DESCRIPTOR:
      status = Reply(request, &kHidDescriptor, sizeof(kHidDescriptor));
      break;
    case IOCTL_HID_GET_REPORT_DESCRIPTOR:
      status = Reply(request, kReportDescriptor, sizeof(kReportDescriptor));
      break;
    case IOCTL_HID_GET_DEVICE_ATTRIBUTES: {
      HID_DEVICE_ATTRIBUTES attributes;
      RtlZeroMemory(&attributes, sizeof(attributes));
      attributes.Size = sizeof(attributes);
      attributes.VendorID = FARLINK_KEYBOARD_VENDOR_ID;
      attributes.ProductID = FARLINK_KEYBOARD_PRODUCT_ID;
      attributes.VersionNumber = FARLINK_KEYBOARD_VERSION;
      status = Reply(request, &attributes, sizeof(attributes));
      break;
    }
    case IOCTL_HID_READ_REPORT:
      status = WdfRequestForwardToIoQueue(request, keyboard->reads);
      if (NT_SUCCESS(status)) {
        DeliverReports(keyboard);
        return;
      }
      break;
    case IOCTL_HID_WRITE_REPORT:
    case IOCTL_UMDF_HID_SET_OUTPUT_REPORT:
      status = QueueKeyState(keyboard, request);
      break;
    default:
      status = STATUS_NOT_IMPLEMENTED;
      break;
  }
  WdfRequestComplete(request, status);
  DeliverReports(keyboard);
}

static VOID ForgetKeyboard(WDFOBJECT device) {
  KEYBOARD* keyboard = GetKeyboard(device);
  if (keyboard->key) BCryptDestroyKey(keyboard->key);
  if (keyboard->ecdsa) BCryptCloseAlgorithmProvider(keyboard->ecdsa, 0);
  if (keyboard->sha256) BCryptCloseAlgorithmProvider(keyboard->sha256, 0);
}

static NTSTATUS AddKeyboard(WDFDRIVER driver, PWDFDEVICE_INIT init) {
  WDF_OBJECT_ATTRIBUTES attributes;
  WDF_IO_QUEUE_CONFIG queue;
  WDFDEVICE device;
  KEYBOARD* keyboard;
  NTSTATUS status;
  UNREFERENCED_PARAMETER(driver);

  // mshidumdf.sys is the function driver. This driver answers beneath it.
  WdfFdoInitSetFilter(init);
  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, KEYBOARD);
  attributes.EvtCleanupCallback = ForgetKeyboard;
  status = WdfDeviceCreate(&init, &attributes, &device);
  if (!NT_SUCCESS(status)) return status;
  keyboard = GetKeyboard(device);

  status = BCryptOpenAlgorithmProvider(&keyboard->ecdsa, BCRYPT_ECDSA_P256_ALGORITHM,
                                       NULL, 0);
  if (!NT_SUCCESS(status)) return status;
  status = BCryptOpenAlgorithmProvider(&keyboard->sha256, BCRYPT_SHA256_ALGORITHM,
                                       NULL, 0);
  if (!NT_SUCCESS(status)) return status;

  WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
  attributes.ParentObject = device;
  status = WdfSpinLockCreate(&attributes, &keyboard->lock);
  if (!NT_SUCCESS(status)) return status;

  // mshidumdf.sys turns the HID class driver's internal requests into
  // ordinary device control requests, the only kind UMDF delivers.
  WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue, WdfIoQueueDispatchParallel);
  queue.EvtIoDeviceControl = HandleRequest;
  status = WdfIoQueueCreate(device, &queue, WDF_NO_OBJECT_ATTRIBUTES,
                            WDF_NO_HANDLE);
  if (!NT_SUCCESS(status)) return status;

  WDF_IO_QUEUE_CONFIG_INIT(&queue, WdfIoQueueDispatchManual);
  queue.PowerManaged = WdfFalse;
  return WdfIoQueueCreate(device, &queue, WDF_NO_OBJECT_ATTRIBUTES,
                          &keyboard->reads);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry) {
  WDF_DRIVER_CONFIG config;
  WDF_DRIVER_CONFIG_INIT(&config, AddKeyboard);
  return WdfDriverCreate(driver, registry, WDF_NO_OBJECT_ATTRIBUTES, &config,
                         WDF_NO_HANDLE);
}
